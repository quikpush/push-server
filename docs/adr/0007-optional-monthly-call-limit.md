# 0007. Optional monthly call limit

## Status

Proposed, 2026-12-30. Changes one point of ADR 0006: the monthly call quota no longer always blocks.

## Context

ADR 0006 refuses a send with `429` once a user has used up the API calls per month of their plan. We
want to be able to run the server without that refusal, and to turn it back on without a new release.

## Decision

- `enforce_monthly_calls` in the `[server]` section decides whether the monthly call quota refuses
  sends. It is `false` by default. It is read at startup, so a change needs a restart.
- Only the monthly call quota is optional. The per-minute call limit and both message limits always
  apply.
- Calls are counted either way, so that the usage and its history stay complete. When a call cannot be
  counted because of the database, the answer is still `503`.
- The OpenAPI files that the server answers with say whether it enforces the quota. The files in `docs/`
  are Mustache templates with both texts, and the server renders them at startup with bustache. Only
  descriptions differ: the schemas and examples stay the same, so a generated client works with either
  configuration.
- The tags stand only inside descriptions, so the templates are valid OpenAPI files too.
- `cmake/ports/bustache` replaces vcpkg's port of bustache. Its parser passes characters to
  `std::isspace` as signed values, which stops a debug build with MSVC at the first accented letter of
  the French file. Our port adds the missing casts and is otherwise the same.
- The answers have the same form either way. `GET /v1/users/me/usage` still shows `calls_per_month`, and the
  `X-RateLimit` headers describe the per-minute limit, which still applies.

## Consequences

- A server that is upgraded without a change to its configuration stops enforcing the quota.
- With the option off, a user can send past `calls_per_month`, up to the message limits of the plan.
- People can read in the API reference whether the quota is enforced, but `GET /v1/users/me/usage` does
  not say it, so a program cannot easily find out.
- The files in `docs/` contain both texts, so a tool that reads them directly shows both.
- The bustache port must be updated by hand. It can be removed once vcpkg has a version with the fix.
- Turning the option on applies to what was already counted this month, so a user who is over the quota
  by then is refused at once.
