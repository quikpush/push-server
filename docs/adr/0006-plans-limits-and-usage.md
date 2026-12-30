# 0006. Plans, limits and usage

## Status

Proposed, 2026-12-27. ADR 0008 changes the name of the send route.

## Context

With API keys (ADR 0005), a backend or a script can call the API without limit. What a user may use
should depend on what they pay for, and users should later be able to see what they used.

## Decision

- Limits belong to the user. All keys and sessions of a user share them.

  | | Free | Plus | Pro |
  |---|---|---|---|
  | API calls per minute | 60 | 300 | 1,200 |
  | API calls per month | 100,000 | 1,000,000 | 10,000,000 |
  | Messages per day | 5,000 | No cap | No cap |
  | Messages per month | 25,000 | 250,000 | 2,000,000 |

- A paid plan is a row in `user_plans`, changed with SQL:

  ```sql
  INSERT INTO user_plans (owner, plan, paid_until)
  VALUES ('<user uuid>', 'plus', '2027-02-01 00:00:00+00')
  ON CONFLICT (owner) DO UPDATE SET plan = EXCLUDED.plan, paid_until = EXCLUDED.paid_until;
  ```

  The plan is `plus` or `pro`. A user without a row, or whose `paid_until` has passed, has Free. The
  row is read on every counted request, so a change takes effect at once. What was already counted stays.
- The windows are calendar ones in UTC, by Postgres's clock: a minute starts on the minute, a day at
  midnight and a month on the 1st.
- A call is a request that authenticated, with a key or a session, whatever it is answered with
  afterwards. A call that a call limit refuses is not counted. Login, register, `/health` and the
  OpenAPI files are not counted or limited.
- A message is a valid send that was accepted. It counts once, however many devices it reaches, and it
  stays counted when FCM does not deliver it or the send then fails.
- The per-minute limit blocks every authenticated endpoint. The monthly call quota and both message
  limits block only `POST /v1/users/{user-id}/messages`, so that a user over them can still manage
  devices and tokens and delete the account. A blocked request gets `429`. ADR 0007 makes the monthly
  call quota optional, and off by default.
- When two call limits, or two message limits, are reached at once, the one whose window ends last is
  reported, so that waiting for `Retry-After` is enough for it. Call limits are checked first.
- Calls and messages are each checked and counted by one SQL statement, so that requests in parallel,
  also to several server instances, cannot exceed a limit.
- The same statement adds to the history, per user, credential and route, in hourly, daily and monthly
  buckets at once. No job rolls hours up into days.
- The history that is kept is the current bucket and the 72 hours, 33 days or 12 months before it.
- When the limits cannot be checked because of the database, the answer is `503` and nothing is done.
  Letting the request through would lift every limit for as long as the failure lasts.
- A counted request is answered with `X-RateLimit-Limit`, `X-RateLimit-Remaining` and
  `X-RateLimit-Reset` for the per-minute limit, also when a limit refused it.
- Deleting an account deletes its usage and plan, after Kratos has deleted the identity. A failure there
  is logged and does not change the answer. Deleting a key keeps its usage, so that totals stay right.
- `GET /v1/users/me/usage?granularity=hour|day|month` shows the plan, its limits, the current counts
  and the history that is kept. A key needs ReadAccount. The call is counted like any other, so it is
  part of the answer. A key appears under the hash of its token, which is its id.
- Every server instance cleans up at startup and then every hour. The endpoint leaves out what is past
  retention, whether or not it has been removed yet.
- The cleanup deletes old history in batches of at most 10,000 rows, each its own transaction, because
  one statement over a large backlog could hit the query timeout every time and never finish. An
  advisory lock makes the batches of several instances, and account deletions, take turns.
- An hour after a deletion was completed (`completed_at` in `deleted_owners`, ADR 0004), the cleanup
  deletes the usage and plan of that owner again, which catches requests that were in progress during
  the deletion, and then removes the row. When the first step fails, the row stays for the next run.
- A row without `completed_at` whose deletion started over an hour ago is removed, so that an
  interrupted deletion does not refuse new keys for ever. The usage and plan of that owner stay.
- A failed cleanup is logged and tried again the next hour. Shutdown waits for the step in progress
  and skips the rest.

## Consequences

- Every authenticated request costs database statements of its own: one reads the plan and one counts.
  A refused one reads the counters as well, and a send also counts its message in the same way.
- Requests of one user wait for each other while they are counted, because they update the same row.
- Every authenticated endpoint needs the database now, logout and validate included.
- Logout and validate take an operation slot now, so that shutdown waits until their
  call is counted. They share `max_pending_sends` with the device and token requests and account
  deletion, and answer `503` when the server is busy.
- The usage store has its own pool of `connections` database connections.
- Calendar windows allow up to twice the per-minute limit in a short time around the start of a minute.
- The monthly call count can pass the quota, because calls to other endpoints go on and are counted.
- Usage and plan rows can remain for an hour or two after an account is deleted: when their deletion
  fails, or when a request that was still in progress counts after it. They stay longer while the
  cleanup keeps failing, and for good when the completion of the deletion could not be recorded or when
  a request counts after the cleanup removed the row.
