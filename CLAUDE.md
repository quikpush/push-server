## Project
The QuikPush push server is the core server that receives push messages as JSON. Apps register devices over HTTP, backends send pushes to all devices of a user, to Android through Firebase Cloud Messaging (FCM) and to browsers with Web Push, and devices are stored in Postgres; the API is in README.md and the design in docs/adr/0002-push-server.md. C++23, CMake, vcpkg (Drogon, nlohmann-json, OpenSSL, toml11, CLI11, stduuid, Catch2). Licensed under AGPL-3.0-only with an attribution term in NOTICE. Coding standards in docs/CodingStandards.md.

## Approach
- Read existing files before writing. Don't re-read unless changed.
- Thorough in reasoning, concise in output.
- Skip files over 100KB unless required.
- No sycophantic openers or closing fluff.
- No emojis or em-dashes, anywhere (code, comments, docs, commit messages, pull requests).
- Do not guess APIs, versions, flags, commit SHAs, or package names. Verify by reading code or docs before asserting.
- Record significant decisions as a new ADR in `docs/adr/` and add it to its README.

## Hard rules
- A human is in control of everything. No automated submissions: commit, push or open a pull request only when the user explicitly asks for that action in the current conversation. Never merge, never enable auto-merge.
- Never commit, push or merge to `master` or `main`. Create a branch from `master` first; changes land through a reviewed pull request that a human squashes and merges.
- C++23.

## Coding standards
- Follow docs/CodingStandards.md for all C++ (lowercase .hpp/.cpp file names, PascalCase types, methods, namespaces and struct fields, m_PascalCase members, camelCase locals, UPPER_SNAKE_CASE constants, explicit types over auto, const pointers, C++ casts only, enum class, no using namespace for external namespaces, one of virtual/override/final, one member-init place per class, [[nodiscard]] on checked results, Allman braces, 4 spaces, unindented namespace contents).
- Every new .cpp/.hpp file starts with the copyright header below, then one blank line (section 4.8 of docs/CodingStandards.md). `${YEAR}` is the current year when the file is created and is never updated. `${AUTHOR}` is the full name of the user who asked for the file (take it from `git config user.name`), never Claude or another AI. Do not change the header of an existing file. Never add it to generated or third-party code.
  ```cpp
  // Copyright (c) ${YEAR} ${AUTHOR}
  // This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
  // SPDX-License-Identifier: AGPL-3.0-only
  ```
- Namespace: `QuikPush`. Repository specifics are in section 13 of docs/CodingStandards.md.

## Build
- `bootstrap.bat` (Windows) or `bootstrap.sh` (Linux), then `cmake --build build`. Uses `VCPKG_ROOT` if it points at a vcpkg checkout, else clones vcpkg into `vcpkg/` (gitignored). Output goes to `bin/`.
- Lint with `cmake -P cmake/lint.cmake` (or `cmake --build build --target lint`) before asking for a review; `cmake --build build --target format` applies clang-format. Needs Python 3 and LLVM 20+ on `PATH`.

- Test with `ctest --test-dir build -C Debug --output-on-failure`. The Postgres tests are skipped unless `QUIKPUSH_TEST_PG_HOST` is set (see README.md).

## Git
- Branches: `feat/<topic>`, `fix/<topic>`, `hotfix/<topic>`, `docs/<topic>` (documentation only), created from `master`.
- Every change reaches `master` through a reviewed pull request, squashed on merge.
- Files are CRLF except `*.sh` (LF); keep existing line endings.
