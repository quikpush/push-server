# 0003. OpenAPI files and cross-origin requests

## Status

Proposed, 2026-12-19. ADR 0009 changes which requests about devices websites can make.

## Context

The website shows an API reference built from the OpenAPI file, in English and French, and lets
people manage their account, list their devices and send messages to them. All are requests from a
browser to another origin, which the server did not allow. The reference should also describe the
server that is running, not another version.

## Decision

- The server answers with its own description at `/openapi.yaml` and `/openapi.fr.yaml`. CMake puts
  both files in the binary, so there is nothing to install or configure next to it.
- The French description is a separate file. A test checks that both have the same structure, so only
  the text can differ.
- The two files are public and can be read from any origin.
- Other cross-origin requests are allowed only for the origins in `allowed_origins`, and only to the
  five account endpoints, the messages endpoint and `GET /v1/devices` that the website uses. The list
  is empty by default. A value that is not an exact origin stops the server at startup.
- Cookies are never allowed in cross-origin requests. Sessions use the `Authorization` header.

## Consequences

- A change to the API must be written in both files.
- Changing the text of the description needs a new build of the server.
- The website shows no reference while the server is down.
- Websites cannot register or remove devices from a browser. That needs a change to the list of
  endpoints.
- An allowed website that has the user's session token can read the FCM tokens of the user's devices,
  because `GET /v1/devices` returns them.
