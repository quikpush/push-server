# QuikPush Push Server

The core push server for QuikPush. Apps register their devices with it, and backends
send push messages as JSON to all devices of a user. Delivery goes through Firebase
Cloud Messaging (FCM).

## Status

Early development. Pushes are sent to Android devices; iOS devices can register but
are not sent to yet. The API may still change.

## Run

You need:

- A Postgres database. The server creates its table, not the database.
- A Firebase service account, for its project id, client email and private key.
- An HTTP endpoint that checks the session tokens of your app. The server sends it an
  empty `POST` with `Authorization: Bearer <session token>`. It answers `200` with
  `{"identity_id": "<user uuid>"}`, or `401` or `403` for an invalid session.
- A reverse proxy that handles TLS, because the server speaks plain HTTP.

Copy [config/server.toml](config/server.toml), fill it in, and start the server:

```
pushserver --config server.toml
```

Without `--config` it reads `/etc/quikpush/server.toml`, or `C:\.quikpush\server.toml`
on Windows.

## API

Bodies are JSON, up to 64 KB. Errors are answered with `{"error": "<reason>"}`.

### Register a device

Called by the app at every start, which also keeps the device from expiring.

```
PUT /v1/devices
Authorization: Bearer <session token>

{"device_token": "<FCM token>", "platform": "android"}
```

`platform` is `android` or `ios`. The session token can also be sent in the body as
`session_token`; the header wins when both are there. The answer is `204`.

### Remove a device

```
DELETE /v1/devices
Authorization: Bearer <session token>

{"device_token": "<FCM token>"}
```

The answer is `204`, or `404` when the device is not registered for this user.

### Send a push

Called by your backend with the API key from the configuration file.

```
POST /v1/users/<user uuid>/messages
Authorization: Bearer <API key>

{"data": {"type": "new_mail"}, "exclude_device_token": "<FCM token>", "wait": false}
```

| Field | Meaning |
|-------|---------|
| `data` | Required. Strings for the app, up to 4096 bytes in all. FCM reserves the keys `from`, `message_type`, `google.*` and `gcm.*`. |
| `exclude_device_token` | Optional. A device that gets no push, such as the one that made the change. |
| `wait` | Optional. `false` answers `202` right away. `true` answers `200` after sending, with the number of devices in each state: `{"sent": 1, "failed": 0, "removed": 0, "skipped": 0}`. |

A failed device keeps its registration. A removed one had expired or is no longer known
to FCM. A skipped one is an iOS device.

### Status codes

| Code | Meaning |
|------|---------|
| `400` | The body or the user id is invalid. |
| `401` | The session token or the API key is missing or invalid. |
| `413` | The body is too large. |
| `503` | The database or the auth service is not available, too many sends are pending, or the server is shutting down. Try again later. |

`GET /health` answers `200` while the server runs.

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
Use a database made for testing, because the tests leave rows behind:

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
