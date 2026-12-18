# 0002. Push server

## Status

Proposed, 2026-12-17.

## Context

The repository was a scaffold without a server. The push code of the cobalt mail server does what
the first version needs: devices register with the session of their user, and a push goes to all
devices of a user through Firebase Cloud Messaging (FCM). It depends on cobalt's RPC layer, its
private common library and libcurl, and it blocks a thread per request.

## Decision

- The push code is ported from cobalt into the namespace `QuikPush`. Only what it uses is taken
  over, so the repository has no private submodules.
- The interface is HTTP with JSON bodies, described in the README. Apps register and remove
  devices; backends send. The end-to-end encrypted variant of cobalt is left out: the payload is a
  map of strings that the app defines.
- Drogon serves HTTP and is also the HTTP client and the Postgres client, so one set of event
  loops does everything and no request blocks a thread.
- Devices are stored in Postgres and read on every send, so several instances can share a
  database. A device can belong to several users.
- The server does not know any sessions. It forwards the session token of an app to a configured
  URL, which answers with the user's UUID. Backends use one API key from the configuration file.
- TLS is left to a reverse proxy. The server listens on 127.0.0.1 by default.
- A send is answered with 202 before it is done, unless the caller asks to wait. Pending sends are
  kept in memory, with a limit, and get 10 seconds to finish at shutdown.
- A device is removed only when FCM says that its token is unregistered or names the token as the
  invalid field. cobalt removed it after any `INVALID_ARGUMENT`, but FCM also answers that to a
  payload it refuses, and here the payload comes from the caller.

## Consequences

- Pushes that were accepted but not sent are lost when the process is killed, and nothing retries
  a push that FCM could not take. A durable queue in Postgres is planned.
- There is one Firebase project per server. Credentials per QuikPush project, stored in the
  database, are planned.
- iOS devices can register, but nothing is sent to them yet.
- The auth service is asked on every registration. While it is down, devices cannot register or
  unregister, but pushes are sent.
- Drogon brings in trantor, jsoncpp, c-ares and libpq, which makes the first build slow. On Linux,
  libpq needs bison and flex.
