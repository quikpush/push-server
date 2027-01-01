# 0009. Web Push delivery to browsers

## Status

Proposed, 2026-12-31. Changes the cross-origin rules of ADR 0003.

## Context

Browsers can register, and the server gives out its VAPID public key, but no push reaches them. A browser
is reached with Web Push (RFC 8030): the server sends an encrypted message to an endpoint that the browser
got from its push service. The website sends that endpoint and the two keys of the subscription when it
registers the browser, and its service worker reads the decrypted message as the flat `data` object.

The limits and rules that matter here:

- A push service takes a body of 4096 bytes, which holds at most 3993 bytes of plaintext (RFC 8291).
- A message is encrypted for one subscription (RFC 8291) and the server identifies itself with a signed
  token (RFC 8292), which names a contact of the operator.
- `TTL` is mandatory (RFC 8030).

## Decision

### Subscriptions

- A browser platform must send `extra` with its subscription, else the registration is refused with `400`.
  `extra` is ignored for the other platforms. Registering again replaces the stored subscription.
- The server sends requests to the endpoint, which a user chooses, so it accepts only `https` URLs of the
  known push services: `fcm.googleapis.com`, `updates.push.services.mozilla.com`, `*.push.apple.com` and
  `*.notify.windows.com`, without a port or user information. Without this list, any user could make the
  server send requests to internal addresses (SSRF).
- The keys are checked at registration: `p256dh` must be an uncompressed point on the P-256 curve and
  `auth` 16 bytes.
- The subscription is stored in three nullable columns of `push_devices`. The server only creates missing
  tables and never alters an existing one, so the operator adds the columns to an older table by hand.
  `GET /v1/devices` does not return the subscription, and it is not logged, because an endpoint is a
  secret address. The `device_token` of a browser stays an identifier that the website chooses, so
  removing a device and `exclude_device_token` work as before.

### Cross-origin requests

- Allowed origins may also call `PUT` and `DELETE /v1/devices`, so that a browser can register and remove
  itself from the website.

### Sending

- `vapid.subject`, a `mailto:` or `https://` address, is required. The server does not start without it, and
  it checks at startup that the private key belongs to the public key.
- Messages are encrypted as RFC 8291 says, with `aes128gcm` in one record, and signed with an ES256 token
  for the origin of the endpoint. OpenSSL does the cryptography. A token is reused until it has under an
  hour left.
- The request asks the push service to keep the message for 28 days (`TTL`), as FCM does by default, with
  `Urgency: high`. The endpoint is checked against the list again before every send, and one that fails
  counts as a failed send with no request made.
- Each origin has a small connection pool of its own. Only the most recently used origins are kept, and
  only the most recently used tokens, because wildcard hosts let users make up origins.
- FCM and Web Push are independent: a failed FCM login does not stop sends to browsers, and the other way
  round.
- A device on `android` goes to FCM, a device with a subscription goes to Web Push, and any other one is
  skipped. A push service that answers `404` or `410` no longer knows the subscription, so the device is
  removed. Any other failure keeps it, and nothing is retried, as for FCM (ADR 0002).
- `data` is limited to 3584 bytes for all platforms, down from 4096, measured on the serialized JSON. One
  limit for everything means that a message the server accepts can be sent to every device of the caller,
  and it leaves room below the 3993 bytes that Web Push holds.

## Consequences

- A browser that registered before this change has no subscription and gets no push until it registers
  again.
- A browser on a push service that is not listed cannot register. Adding one needs a new build.
- An allowed website that has the user's session token can register and remove devices of the user.
- A configuration without `vapid.subject` stops the server, so it must be added before the upgrade that
  brings sending.
- A `push_devices` table from an older version must get the new columns before the upgrade, with the SQL in
  README.md. Without them, registering, listing and sending to devices fail.
- Senders whose `data` is between 3585 and 4096 bytes get `400` once the new limit applies, and have to
  shorten their messages. The website and integrations have to follow.
- A stored subscription is only as secret as the database.
