# 0008. Send to the caller's own devices

## Status

Proposed, 2026-12-30. Changes the send route and the order of checks in ADR 0005, and the name of the
send route in ADR 0006.

## Context

A push was sent with `POST /v1/users/{user-id}/messages`. The server already knows the owner from the API
key or session, and only compared it with the user id in the path. Integrations such as Uptime Kuma would
have to ask their users for an id that a key cannot look up.

## Decision

- `POST /v1/messages` sends to all devices of the caller, who is the owner of the API key or session. The
  body, the SendMessages permission, the limits, the counting and the `200` and `202` answers stay the same.
- The old path was removed without an alias, a redirect or a deprecation period, because there were no
  active users. It answers `404` like any unknown path.
- The `401` for a user id that does not match the caller is gone. A request is now checked in this order: a
  free operation slot (`503`), authentication (`401`, `503`), the call limits of ADR 0006 (`429`, `503`),
  permission (`403`), and only then the body (`400`).
- The field `to` in the body is reserved for sending to other users, which this decision does not add. A body
  that contains it, whatever its value, is refused with `400`. Other unknown fields are ignored, so without
  this check a message meant for somebody else would go to the caller's own devices.
- The path is fixed, so the cross-origin rules of ADR 0003 now look it up in the list of fixed routes.
- The usage history is not migrated. It stores the name of the route, so sends from before this change stay
  under `POST /v1/users/{user-id}/messages` and new ones are counted under `POST /v1/messages`.

## Consequences

- An integration needs only the address of the server and an API key.
- A client that still uses the old path gets `404` and must be changed.
- `GET /v1/users/me/usage` returns the rows with the old name until they are past retention, so a bucket from
  the time of the change can have a row for each name.
- The old rows do not affect the limits, which are checked against the counters in `usage_limits`. Those are
  kept per user, not per route, so what was counted before the change still counts in the current windows.
- Sending to other users can be added later with `to`, without a new route. It needs a decision of its own
  about who may send to whom.
