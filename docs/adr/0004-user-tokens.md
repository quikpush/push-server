# 0004. User-generated tokens

## Status

Proposed, 2026-12-24.

## Context

Users need tokens that they generate themselves, with a name, an optional expiry and permissions.
Kratos holds sessions, not tokens like these, so the push server has to store them. A copy of the
database must not be enough to use somebody's token.

## Decision

- A token is `qkp_` followed by 43 characters from A-Z, a-z and 0-9, chosen with OpenSSL's random
  generator. Without punctuation, a token is easy to select and copy.
- Only the SHA-256 of the whole token is stored, as lowercase hex. The token holds 256 random bits,
  so it cannot be guessed from the hash and needs no salt or slow hash.
- Tokens are in the Postgres table `tokens`. The primary key is the owner and the hash, and the hash
  is also unique by itself, so a token leads to exactly one user.
- A user cannot have two tokens with the same name. A unique constraint on the owner and the name
  enforces this, because a check before the insert would let two simultaneous requests through.
- A user can have at most 100 tokens, expired ones included. Creating a token takes a Postgres advisory
  lock for the user, so that simultaneous requests cannot exceed the limit.
- The API gives and takes the times of a token in whole seconds since 1970-01-01 UTC, as signed 64-bit
  values. An expiry must be in the future.
- A token keeps the time of its creation, set by Postgres's clock.
- `permissions` is a 16-bit unsigned value. Postgres has no unsigned types, so the column is an
  `INTEGER` with a check for 0 to 65535.
- A token is removed by its owner and hash. The hash cannot be used as a token, so it is safe to show
  to the owner as an id.
- Deleting an account removes its tokens before the identity. If that fails, the account is kept.
  In the same transaction, under the same advisory lock as creating a token, it marks the owner in the
  table `deleted_owners`, and no token is created for a marked owner. The mark is removed when Kratos
  keeps the account. When Kratos deletes it, or answers that it is already gone, the completion is
  recorded under the same lock, which also removes any token of the owner. Cancelling never removes a
  completed mark, but a later deletion that removes the tokens reopens it as not completed. The
  cleanup of ADR 0006 removes a completed mark an hour after the completion, and a mark that was not
  completed an hour after the deletion started.
- Validating a token and setting its last-used time are one statement, and Postgres's clock decides
  whether the token has expired.

## Consequences

- A token can be shown only once, when it is created. A user who loses it creates another.
- Every validation writes to the database.
- An unknown and an expired token give the same answer. A database error gives a different one, so
  callers can answer 503 instead of 401.
- A token cannot be created while its account is being deleted. If the mark of a kept account cannot
  be removed, which is logged, its owner cannot create tokens until the cleanup removes the row.
- A second deletion that starts after the first completed, and then fails in Kratos with something
  other than 404, lifts the mark.
- Expired tokens stay in the table and in the user's list, and keep their name taken until removed.
