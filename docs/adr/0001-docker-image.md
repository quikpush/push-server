# 0001. Docker image

## Status

Proposed, 2026-12-17.

## Context

CI publishes the push server as archives on GitHub releases: a rolling `latest` prerelease from
`master` and a draft release for each `vX.Y.Z` tag. A server is easier to deploy as a container
image.

## Decision

- The image is published to Docker Hub as `quikpush/push-server`.
- The `Dockerfile` copies the Linux Clang executable that CI already built, linted and packaged.
  It does not compile anything, so the image and the release archive hold the same executable.
- The base image is `ubuntu:24.04`, the release that CI builds on.
- A push to `master` updates the `latest` tag. A `vX.Y.Z` Git tag publishes the image tag of the
  same name and leaves `latest` alone, so `latest` means the same as on GitHub.
- Publishing is a CI job of its own, so the Docker actions do not get the write access to the
  repository that the release job needs.

## Consequences

- The repository needs the secrets `DOCKER_USERNAME` and `DOCKER_PASSWORD` (an access token).
- The image is x64 only, because CI builds no other Linux architecture.
- The CI runner and the base image must move to a new Ubuntu release together.
- A `vX.Y.Z` image is public as soon as CI finishes, while the GitHub release is still a draft.
