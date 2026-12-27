# Rate limits with Traefik

This is an example of per-IP limits in front of the push server, for Traefik 3 and Docker
Compose. These limits only stop floods: they count requests per address and know nothing about
users. The server itself enforces the plans, per user (see "Plans and limits" in the
[README](../README.md#plans-and-limits) and
[ADR 0006](adr/0006-plans-limits-and-usage.md)).

| Middleware | Applies to | Limit per IP | Router priority |
|------------|------------|--------------|-----------------|
| `auth-rl` | `/v1/auth/login` and `/v1/auth/register` | 5 per minute, burst 5 | 1000 |
| `key-rl` | An `Authorization` header shaped like an API key | 200 per second, burst 400 | 500 |
| `api-rl` | Everything else | 20 per second, burst 40 | 100 |

## Only let Cloudflare reach the origin

The limits group callers by the `CF-Connecting-IP` header, which Cloudflare sets to the address
of the caller. **The origin must only be reachable through Cloudflare**, for example with a
firewall that admits only Cloudflare's addresses. Anyone who can reach Traefik directly can set
the header themselves and get a new limit with every value.

Requests without the header all share one limit. Without Cloudflare in front, remove the three
`sourcecriterion` labels, and Traefik groups by the address that connects to it.

## Compose file

Replace `push.example.com`. `./quikpush` holds `server.toml` and the private key, as under
"Docker" in the [README](../README.md#docker), with `bind_address = "0.0.0.0"`. The server also
reads the configuration file of Ory Kratos: put `kratos.yml` in the same directory and set
`config = "/etc/quikpush/kratos.yml"` under `[kratos]` in `server.toml`. Postgres and Kratos
are not shown. No certificate is configured, so Traefik answers with a self-signed one:
add your own.

```yaml
services:
  traefik:
    image: traefik:v3.8
    command:
      - --providers.docker=true
      - --providers.docker.exposedbydefault=false
      - --entrypoints.websecure.address=:443
    ports:
      - "443:443"
    volumes:
      - /var/run/docker.sock:/var/run/docker.sock:ro

  pushserver:
    image: quikpush/push-server:latest
    volumes:
      - ./quikpush:/etc/quikpush:ro
    labels:
      - 'traefik.enable=true'
      - 'traefik.http.services.push.loadbalancer.server.port=8080'

      # Login and register
      - 'traefik.http.routers.push-auth.rule=Host(`push.example.com`) && PathRegexp(`(?i)^/v1(/|%2F)auth(/|%2F)(login|register)$$`)'
      - 'traefik.http.routers.push-auth.priority=1000'
      - 'traefik.http.routers.push-auth.entrypoints=websecure'
      - 'traefik.http.routers.push-auth.tls=true'
      - 'traefik.http.routers.push-auth.service=push'
      - 'traefik.http.routers.push-auth.middlewares=auth-rl'
      - 'traefik.http.middlewares.auth-rl.ratelimit.average=5'
      - 'traefik.http.middlewares.auth-rl.ratelimit.period=1m'
      - 'traefik.http.middlewares.auth-rl.ratelimit.burst=5'
      - 'traefik.http.middlewares.auth-rl.ratelimit.sourcecriterion.requestheadername=CF-Connecting-IP'

      # Requests with something shaped like an API key
      - 'traefik.http.routers.push-key.rule=Host(`push.example.com`) && HeaderRegexp(`Authorization`, `^Bearer qkp_[A-Za-z0-9]{43}$$`)'
      - 'traefik.http.routers.push-key.priority=500'
      - 'traefik.http.routers.push-key.entrypoints=websecure'
      - 'traefik.http.routers.push-key.tls=true'
      - 'traefik.http.routers.push-key.service=push'
      - 'traefik.http.routers.push-key.middlewares=key-rl'
      - 'traefik.http.middlewares.key-rl.ratelimit.average=200'
      - 'traefik.http.middlewares.key-rl.ratelimit.period=1s'
      - 'traefik.http.middlewares.key-rl.ratelimit.burst=400'
      - 'traefik.http.middlewares.key-rl.ratelimit.sourcecriterion.requestheadername=CF-Connecting-IP'

      # Everything else
      - 'traefik.http.routers.push-api.rule=Host(`push.example.com`)'
      - 'traefik.http.routers.push-api.priority=100'
      - 'traefik.http.routers.push-api.entrypoints=websecure'
      - 'traefik.http.routers.push-api.tls=true'
      - 'traefik.http.routers.push-api.service=push'
      - 'traefik.http.routers.push-api.middlewares=api-rl'
      - 'traefik.http.middlewares.api-rl.ratelimit.average=20'
      - 'traefik.http.middlewares.api-rl.ratelimit.period=1s'
      - 'traefik.http.middlewares.api-rl.ratelimit.burst=40'
      - 'traefik.http.middlewares.api-rl.ratelimit.sourcecriterion.requestheadername=CF-Connecting-IP'
```

Compose reads `$$` as a single `$`.

## How requests are sorted

- Traefik uses the matching router with the highest priority. A login or register request
  therefore stays under `auth-rl` even with a made-up key in its `Authorization` header.
- The server accepts these two paths in any letter case, and with a slash written as `%2F`, so
  the rule of `push-auth` does too. A plain ``Path(`/v1/auth/login`)`` would let
  `/V1/AUTH/LOGIN` pass under a weaker limit.
- `push-key` only looks at the shape of the header. A key that does not exist gets the higher
  limit too, though the server refuses it with `401` where a key is needed.
- The server also takes other spellings, such as `bearer qkp_...` or two spaces after
  `Bearer`. They do not match the pattern, so they get the stricter `api-rl`.

## Limits of these limits

- Traefik removes the count of an address that was silent for about 13 seconds under
  `auth-rl`, and the next request starts with a full burst again. A caller who waits that long
  between bursts gets about 20 logins a minute, not 5.
- A browser sends a preflight request before a login from a website. It counts too.
- Each IPv6 address is counted on its own, and one caller often has many.
- Each Traefik instance counts for itself. With several instances, the limits add up, unless
  they share the counts through Redis (the `redis` option of the middleware).
- Traefik may hold a request for a moment instead of refusing it.

## What a refused caller sees

Traefik answers `429` itself, with the text `Too Many Requests` and the headers `Retry-After`
and `X-Retry-In`. There is no JSON body, no `limit` field and no `X-RateLimit` header, unlike
the server's `429`. There are no CORS headers either, so a website cannot read this answer and
only sees that its request failed.
