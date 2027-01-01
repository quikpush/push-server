# QuikPush Push Server

The core push server for QuikPush. Apps register their devices with it, and push
messages are sent as JSON to all devices of a user. Android devices are reached through
Firebase Cloud Messaging (FCM), and browsers with Web Push. Accounts and sessions are held by [Ory Kratos](https://www.ory.sh/kratos/).

## Status

Early development. Pushes are sent to Android devices and to browsers; iOS and desktop devices can register but get nothing yet. The API may still change.

## Run

You need:

- A Postgres database. The server creates its tables, not the database.
- A Firebase service account, for its project id, client email and private key.
- A VAPID key pair for Web Push. Set `public_key`, `private_key` and `subject` in the `[vapid]`
  section; the server does not start without them, or when the two keys are not a pair. See
  "VAPID keys" below.
- An Ory Kratos server, reachable over plain HTTP. In the `[kratos]` section, set
  `public_url` and `admin_url` to its two APIs and `config` to the path of its
  configuration file, which the server reads too. See
  [config/kratos/kratos.yml](config/kratos/kratos.yml) for an example. The server waits
  up to 30 seconds for Kratos at startup and stops if it is not ready.
- A reverse proxy that handles TLS, because the server speaks plain HTTP.

Copy [config/server.toml](config/server.toml), fill it in, and start the server:

```
pushserver --config server.toml
```

Without `--config` it reads `/etc/quikpush/server.toml`, or `C:\.quikpush\server.toml`
on Windows.

### Upgrading the database

The server creates missing tables at startup but never changes an existing one. Run these changes
by hand, before starting the new version.

A `push_devices` table from before Web Push needs the columns for the subscription of a browser:

```sql
ALTER TABLE push_devices
    ADD COLUMN web_push_endpoint TEXT,
    ADD COLUMN web_push_p256dh TEXT,
    ADD COLUMN web_push_auth TEXT;
```

### VAPID keys

A push service knows the server by its VAPID key pair (RFC 8292). Both keys are in base64url:
`private_key` is the 32 bytes of a P-256 private key, and `public_key` the 65 bytes of its
uncompressed point. `subject` is a `mailto:` or `https://` address at which the push service can
reach you. This generates a pair with OpenSSL:

```
openssl ecparam -name prime256v1 -genkey -noout -out vapid.pem
openssl ec -in vapid.pem -outform DER | tail -c +8 | head -c 32 | openssl base64 -A | tr '+/' '-_' | tr -d '='
openssl ec -in vapid.pem -pubout -outform DER | tail -c 65 | openssl base64 -A | tr '+/' '-_' | tr -d '='
```

The second command prints `private_key` and the third `public_key`, each without a line break.
Then delete `vapid.pem`. Keep the pair: browsers subscribe with the public key, so a new pair ends
their subscriptions.

## API

The full description is in [docs/openapi.yaml](docs/openapi.yaml) (OpenAPI 3.1), with a
French version in [docs/openapi.fr.yaml](docs/openapi.fr.yaml). Change both together: a test
checks that they have the same structure. The server also answers with them at
`GET /openapi.yaml` and `GET /openapi.fr.yaml`, where the text says whether this server enforces
the monthly call limit. The files are [Mustache](https://mustache.github.io/) templates with
both texts, in the sections `{{#enforce_monthly_calls}}` and `{{^enforce_monthly_calls}}`, and the
server renders them at startup.

Bodies are JSON, up to 64 KB. Errors are answered with `{"error": "<reason>"}`, except
`413`, which has no body.

### Accounts and sessions

| Request | Body | Answer |
|---------|------|--------|
| `POST /v1/auth/register` | `{"username": "...", "password": "...", "email": "..."}` | `200` with `username` and `identity_id`. It does not log in. |
| `POST /v1/auth/login` | `{"username": "...", "password": "..."}` | `200` with `username`, `session_token` and `identity_id`. |
| `POST /v1/auth/validate` | None | `200` with `identity_id` when the session is valid. |
| `POST /v1/auth/logout` | None | `200` with `session_token` and `success`. The token stops working. |
| `DELETE /v1/users/me` | None | `200` with `identity_id` and `success`. Deletes the account, its devices, its tokens, its usage and its plan. |

The last three need `Authorization: Bearer <session token>`. `DELETE /v1/users/me` also takes
an API key with WriteAccount (see "Tokens"). The `identity_id` is the user's UUID.

### Tokens

Users can generate tokens of their own, each with a name, permissions, and optionally a
description and an expiry. They work as API keys: send one as `Authorization: Bearer <token>`
instead of a session token. The permissions of a key say what it may do:

| Permission | Endpoints |
|------------|-----------|
| `0x1` ReadAccount | `GET /v1/devices`, `GET /v1/auth/tokens`, `GET /v1/users/me/usage` |
| `0x2` WriteAccount | `PUT /v1/devices`, `DELETE /v1/devices`, `POST /v1/auth/tokens`, `DELETE /v1/auth/tokens/<token id>`, `DELETE /v1/users/me` |
| `0x4` SendMessages | `POST /v1/messages` |

No permission includes another. A session has all of them. `POST /v1/auth/logout` and
`POST /v1/auth/validate` take a session token only.

**A key with WriteAccount amounts to full access to the account:** it can create keys with any
permission, including ones it does not have, and it can delete the account. Keys of a user who is
disabled in Kratos keep working until they are removed.

| Request | Body | Answer |
|---------|------|--------|
| `GET /v1/auth/tokens` | None | `200` with `num_tokens` and `tokens`, ordered by name, expired ones included. |
| `POST /v1/auth/tokens` | `{"name": "...", "permissions": 0, "description": "...", "expires_at": 1893456000}` | `201` with `id` and `token`, and `Cache-Control: no-store`. |
| `DELETE /v1/auth/tokens/<token id>` | None | `204`. The token stops working at once. |

All three need `Authorization: Bearer <session token or API key>`.

| Field | Meaning |
|-------|---------|
| `name` | Required. 1 to 2048 bytes without control characters, unique for the user. |
| `permissions` | Required. An integer from 0 to 7, a bit field: `0x1` (1) ReadAccount, `0x2` (2) WriteAccount, `0x4` (4) SendMessages. Add the bits to combine them. The other bits are reserved, and a token that asks for one is refused with `400`. |
| `description` | Optional. Up to 2048 bytes without control characters, and may be empty. `null` is the same as leaving it out. |
| `expires_at` | Optional. Must be in the future. When left out or `null`, the token never expires. |

The `token` is `qkp_` followed by 43 random letters and digits. It is shown only once,
when it is created. The `id` is its SHA-256 as 64 lowercase hex characters.

Each listed token has `id`, `name`, `created_at` and `permissions`, and `description`,
`expires_at` and `last_used` when it has them. The token itself is never listed. All times
are whole **seconds** since 1970-01-01 UTC, unlike `last_seen` of a device, which is in
milliseconds.

Creating a token is answered with `409` when the user already has one with that name, or
already has 100 tokens, expired ones included. It is also answered with `409` while the
account is being deleted, and after it has been. If a deletion was interrupted, this ends an
hour or two later, when the server cleans up. Deleting is answered with `404` when the id
is malformed, unknown or belongs to another user.

### Register a device

Called by the app at every start, or by the website at every visit, which also keeps the device from
expiring.

```
PUT /v1/devices
Authorization: Bearer <session token or API key>

{"device_token": "<FCM token>", "platform": "android", "device_name": "Pixel 8"}
```

`platform` is one of `android`, `ios`, `windows`, `linux`, `macos`, `chrome`, `firefox`, `brave`,
`opera`, `edge`, `safari` or `samsung internet`. Case is ignored, and it is stored in
lowercase. `device_name` is optional and defaults to `Unknown`.
The session token can also be sent in the body as `session_token`; the header wins when both are
there. An API key is accepted in the header only. The answer is `204`.

A browser, which is one of `chrome`, `firefox`, `brave`, `opera`, `edge`, `safari` or
`samsung internet`, also needs `extra`, its Web Push subscription as
`PushSubscription.toJSON()` gives it. Its `device_token` is an identifier that the website
chooses, such as a random UUID, and keeps for that browser.

```
{
  "device_token": "<identifier of this browser>",
  "platform": "firefox",
  "extra": {
    "endpoint": "https://updates.push.services.mozilla.com/wpush/v2/...",
    "expirationTime": null,
    "keys": { "p256dh": "<base64url>", "auth": "<base64url>" }
  }
}
```

| Field | Meaning |
|-------|---------|
| `extra.endpoint` | An `https` URL of at most 2048 characters on `fcm.googleapis.com`, `updates.push.services.mozilla.com`, `*.push.apple.com` or `*.notify.windows.com`, without a port, user information or fragment. |
| `extra.keys.p256dh` | The browser's public key: an uncompressed P-256 point of 65 bytes, in base64url. |
| `extra.keys.auth` | The authentication secret: 16 bytes, in base64url. |

A browser without a valid subscription is refused with `400`. `expirationTime` is ignored, and
so is `extra` for the other platforms. Registering again replaces the subscription, and
`GET /v1/devices` does not return it.

### Remove a device

```
DELETE /v1/devices
Authorization: Bearer <session token or API key>

{"device_token": "<FCM token>"}
```

The answer is `204`, or `404` when the device is not registered for this user.

### Send a push

Sends to all devices of the caller, who is the owner of the session token or API key. A backend
would use a key that has only SendMessages: `Authorization: Bearer qkp_...`.

```
POST /v1/messages
Authorization: Bearer <session token or API key>

{"data": {"type": "new_mail"}, "exclude_device_token": "<device token>", "wait": false}
```

| Field | Meaning |
|-------|---------|
| `data` | Required. Strings for the app, at most 3584 bytes, counted as one JSON object such as `{"type":"new_mail"}`, so quotes, braces and escapes count too. FCM reserves the keys `from`, `message_type`, `google.*` and `gcm.*`. |
| `exclude_device_token` | Optional. A device that gets no push, such as the one that made the change. For a browser it is the identifier it registered with. |
| `wait` | Optional. `false` answers `202` right away. `true` answers `200` after sending, with the number of devices in each state: `{"sent": 1, "failed": 0, "removed": 0, "skipped": 0}`. |

The field `to` is reserved for sending to other users, which is not possible yet. A body that
contains it, whatever its value, is refused with `400`, so that a message meant for somebody else
does not go to the caller's own devices. Other unknown fields are ignored.

A sent device is one whose message FCM or the browser's push service accepted. A failed device
keeps its registration. A removed one had expired, or FCM or its push service no longer knows it
(`404` or `410` for a browser). A skipped one is on iOS or a desktop platform, which is not sent to
yet, or is a browser that registered without a subscription.

A browser gets the message encrypted for it alone (RFC 8291), and its service worker reads it as
the `data` object: `event.data.json()`. The push service keeps it for up to 28 days while the
browser is offline. The server therefore needs outgoing HTTPS to the push services listed under
[Register a device](#register-a-device) as well as to FCM.

### Get the Web Push key

```
GET /v1/vapid/public-key
```

The answer is `200` with the VAPID public key from the configuration: `{"public_key": "..."}`. A
browser needs it to subscribe to Web Push. No token is needed.

### Plans and limits

Every user has a plan, and all keys and sessions of the user share its limits:

| | Free | Plus | Pro |
|---|---|---|---|
| API calls per minute | 60 | 300 | 1,200 |
| API calls per month | 100,000 | 1,000,000 | 10,000,000 |
| Messages per day | 5,000 | No cap | No cap |
| Messages per month | 25,000 | 250,000 | 2,000,000 |

Minutes, days and months are calendar ones in UTC. A call is every request that authenticated,
whatever it is answered with afterwards, except one that a call limit refused. A message is a
valid send that was accepted; it counts once, however many devices it reaches and whether or
not it is delivered. Login, register, `/health`, `GET /v1/vapid/public-key` and the OpenAPI files are not counted.

The per-minute limit blocks every authenticated endpoint. The other limits block only sending,
so the other endpoints still work, and their calls are still counted. The monthly call limit
blocks only when `enforce_monthly_calls` is `true` in the `[server]` section of the
configuration. It is `false` by default: calls are then still counted, and the usage still shows
them and the limit, but sending goes on past it. A blocked request is
answered with `429`, a `Retry-After` header with the seconds until the window of the limit
ends, and the limit that was reached:

```
{"error": "too many API calls this minute", "limit": "calls_per_minute"}
```

`limit` is `calls_per_minute`, `calls_per_month`, `messages_per_day` or `messages_per_month`.

The answers to counted requests, and to those that a limit refused, have three headers about the
per-minute limit: `X-RateLimit-Limit`, `X-RateLimit-Remaining` and `X-RateLimit-Reset`, the
seconds until the minute ends. When the limits cannot be checked because of a database error,
the answer is `503` and nothing is done.

A user without a paid plan has Free. To give a user Plus or Pro, or to extend it, add the row
in the database; the server creates the table at startup:

```sql
INSERT INTO user_plans (owner, plan, paid_until)
VALUES ('<user uuid>', 'plus', '2027-02-01 00:00:00+00')
ON CONFLICT (owner) DO UPDATE SET plan = EXCLUDED.plan, paid_until = EXCLUDED.paid_until;
```

The plan is `plus` or `pro`. It applies from the next request, and Free applies again as soon
as `paid_until` has passed or the row is deleted.

### Usage

```
GET /v1/users/me/usage?granularity=hour
Authorization: Bearer <session token or API key>
```

An API key needs ReadAccount. `granularity` is required and is `hour`, `day` or `month`, spelled
like that; anything else is answered with `400`. The call itself is counted, so it is part of the
answer.

```
{
  "plan": "free",
  "limits": { "calls_per_minute": 60, "calls_per_month": 100000, "messages_per_day": 5000, "messages_per_month": 25000 },
  "current": { "calls_this_month": 1200, "messages_today": 40, "messages_this_month": 310 },
  "granularity": "hour",
  "usage": [
    { "start": 1798300800, "credential": "session", "route": "GET /v1/devices", "calls": 3, "messages": 0 }
  ]
}
```

`messages_per_day` is `null` on a plan without a daily cap. `current` shows 0 for a window that
has ended. `usage` has one row per bucket, credential and route that was used, ordered by `start`,
`credential` and `route`. `start` is in whole seconds since 1970-01-01 UTC. `credential` is
`session` or the `id` of the API key, as `GET /v1/auth/tokens` lists it; the usage of a deleted key
stays. The current hour and the 72 before it, the current day and the 33 before it, or the current
month and the 12 before it are returned.

The server removes older history at startup and then every hour. The same cleanup removes, an
hour or more after an account was deleted, the usage and plan that were left of it, for example
because a request was still in progress. Several server instances may share one database.

### Status codes

| Code | Meaning |
|------|---------|
| `400` | The body is invalid, or the username or password is wrong. |
| `401` | The session token or API key is missing or invalid. Also a key on logout or validate, or in `session_token`. |
| `403` | The API key lacks the permission that the endpoint needs. |
| `413` | The body is too large. |
| `429` | A limit of the user's plan is reached (see "Plans and limits"). |
| `500` | An unexpected error, a database error in a token or usage request, or the devices or tokens of an account could not be removed. |
| `503` | The database or Kratos is not available, an API key or the limits could not be checked, too many requests are in progress, or the server is shutting down. Try again later. |

The caller and its permission are checked before the body, so a refused caller gets no errors
about the body. The exception is `PUT` and `DELETE /v1/devices` without a bearer token in the
header: their body is read first, because it holds the session token.

Other errors from Kratos keep their status code, such as `409` for a username that is
already taken.

`GET /health` answers `200` while the server runs.

### Calls from a website

Browsers only let a website call the API when its origin is allowed. List the origins in
`allowed_origins` in the `[server]` section, for example `["https://quikpu.sh"]`; it is
empty by default. This covers sending messages, registering, listing and removing devices with
`/v1/devices`, reading the usage with `GET /v1/users/me/usage`, reading the Web Push key with `GET /v1/vapid/public-key` and the requests under "Accounts and sessions" and "Tokens". Allowed websites can read `Retry-After` and the `X-RateLimit` headers. The two OpenAPI files can be read from any website.

## Build

Needs Git, CMake 3.20 or newer and a C++23 compiler, and on Linux also bison and flex.
Dependencies come from [vcpkg](https://vcpkg.io/), which the script sets up if
`VCPKG_ROOT` is not set. The first build compiles them and takes a while.

```
bootstrap.bat          (Windows)
./bootstrap.sh         (Linux)
cmake --build build
```

The executable goes to `bin/`. See [CONTRIBUTING.md](CONTRIBUTING.md) before you
make a change, and [SECURITY.md](SECURITY.md) to report a vulnerability.

### Tests

```
ctest --test-dir build -C Debug --output-on-failure
```

The database tests are skipped unless `QUIKPUSH_TEST_PG_HOST` names a Postgres server.
`QUIKPUSH_TEST_PG_PORT`, `QUIKPUSH_TEST_PG_USER`, `QUIKPUSH_TEST_PG_PASSWORD` and
`QUIKPUSH_TEST_PG_DATABASE` default to `5432`, `postgres`, no password and `postgres`.
Use a database made for testing, because the tests leave rows behind, and a user who may
create databases, because one test makes its own:

```
docker run --rm -d -p 127.0.0.1:5432:5432 -e POSTGRES_PASSWORD=postgres postgres:16
```

## Docker

CI publishes a Linux x64 image to Docker Hub. `latest` follows `master`, and each
release has a tag such as `v0.1.0`.

```
docker run --rm -p 127.0.0.1:8080:8080 -v ./quikpush:/etc/quikpush:ro quikpush/push-server:latest
```

The mounted directory holds `server.toml` and the private key, both readable by the
user `nobody`. In the container, `bind_address` must be `0.0.0.0`.

The `Dockerfile` copies `bin/pushserver` instead of compiling it. To build the image
yourself, build the server on Ubuntu 24.04 first, then run
`docker build -t pushserver .`.

For per-IP limits in front of the server, see [docs/traefik.md](docs/traefik.md), a Compose
example with Traefik.

## License

Copyright (C) 2026 Michael Filion and contributors

Licensed under the [GNU Affero General Public License v3.0](LICENSE)
(`AGPL-3.0-only`), with an additional attribution term in [NOTICE](NOTICE).

In short:

- Commercial use is allowed.
- The attribution in `NOTICE` must be preserved.
- If you distribute a modified version, or let users interact with one over a
  network, you must offer those users its complete source code under the same
  license.

This summary is for convenience only. `LICENSE` and `NOTICE` are the binding
terms.
