# 0005. API key access

## Status

Proposed, 2026-12-26. ADR 0008 changes the send route and removes the owner step from the order of checks.

## Context

ADR 0004 gives users tokens with permissions, but no endpoint accepted them. Backends and scripts
should not need a user's password or session. A user must be able to limit what each token may do.

## Decision

- A user token works as an API key, sent as `Authorization: Bearer <key>`.
- A key needs one permission bit for each endpoint. No bit implies another. Sessions have all of them.

  | Endpoint | Key needs |
  |----------|-----------|
  | `GET /v1/devices` | ReadAccount |
  | `PUT /v1/devices`, `DELETE /v1/devices` | WriteAccount |
  | `POST /v1/users/{user-id}/messages` | SendMessages |
  | `GET /v1/auth/tokens` | ReadAccount |
  | `GET /v1/users/me/usage` | ReadAccount |
  | `POST /v1/auth/tokens`, `DELETE /v1/auth/tokens/{token-id}` | WriteAccount |
  | `DELETE /v1/users/me` | WriteAccount |

- `POST /v1/auth/logout` and `POST /v1/auth/validate` take a session token only. They answer a key
  with `401` without looking it up.
- A key in the body's `session_token` is refused with `401`. As before, the body's token is ignored when
  the header has a bearer token.
- A token with the form of a key is never sent to Kratos. Any other token is treated as a session token.
- One table in the code holds the rules of every authenticated route. The handlers have none of their own.
- A request is checked in this order: a free operation slot (`503`), authentication (`401`, `503`),
  permission (`403`), for a send the owner in the path (`401`), and only then the body (`400`). A
  refused caller therefore learns nothing from errors about the body. Logout and validate take no body.
  ADR 0006 adds a step after authentication, which counts the call against the limits.
- `PUT` and `DELETE /v1/devices` without a bearer token in the header parse the body first, because it
  holds the session token.

## Consequences

- A key with WriteAccount may create a key with any defined bit, including bits it does not have. This
  is deliberate, so a leaked WriteAccount key amounts to full access to the account.
- A key with WriteAccount can also delete the account.
- The server does not ask Kratos about the owner of a key. Keys of a user who is disabled in Kratos
  keep working until they are removed.
- Checking a key does not need Kratos, so keys do not stop working while it is down. Deleting an account
  still needs Kratos.
- Every use of a valid key writes its `last_used`, also when the request is then refused, for example
  with `403`.
- When the database cannot check a key, the answer is `503`, not `401`.
