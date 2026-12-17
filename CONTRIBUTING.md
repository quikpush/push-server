# Contributing to the QuikPush push server

## Human in control

A human is in control of everything that reaches this repository. Nothing is submitted
automatically.

- AI agents and other automation may edit files in a working copy. They commit, push or open a
  pull request only when a human explicitly asks for that specific action, each time.
- Automation never merges a pull request, never enables auto-merge and never pushes to `master`.
- The human who asks for a commit is its author and is responsible for it.
- No bots that open, approve or merge pull requests on their own.

## Coding standards

All C++ in this repository follows the [coding standards](docs/CodingStandards.md): naming,
formatting, language use and the review checklist. Read them before your first change.

## Workflow

1. Update `master` and create a branch from it. Never commit to `master` directly.

   | Prefix | Use for |
   |--------|---------|
   | `feat/<topic>` | New functionality |
   | `fix/<topic>` | Bug fixes |
   | `hotfix/<topic>` | Urgent fixes to a released version |
   | `docs/<topic>` | Documentation only |

2. Make the change, following [docs/CodingStandards.md](docs/CodingStandards.md). Every new
   `.cpp` and `.hpp` file starts with the copyright header from section 4.8. Replace `${YEAR}` with the year you create the
   file and `${AUTHOR}` with your full name; you keep the copyright on files you create and
   license them under AGPL-3.0-only with the additional terms in [NOTICE](NOTICE). Do not change
   the header of an existing file.

   ```cpp
   // Copyright (c) ${YEAR} ${AUTHOR}
   // This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
   // SPDX-License-Identifier: AGPL-3.0-only
   ```

   New functionality comes with automated tests (Catch2) in `src/tests/`, in the same pull request
   (section 10 of the coding standards).
3. Build it: `bootstrap.bat` or `bootstrap.sh`, then `cmake --build build`. Run the tests as the
   [README](README.md#tests) describes.
4. Lint it with `cmake -P cmake/lint.cmake` (needs CMake 3.21, Python 3, and LLVM 20 or newer on `PATH`) and
   fix every finding; `cmake --build build --target format` applies clang-format. On Windows,
   Visual Studio's standard library can need a newer LLVM: error STL1000 names the version.
5. Review everything yourself before you ask anyone else to: read the whole diff, including
   files you did not mean to change, and check it against the checklist in section 12 of the
   coding standards.
6. Push the branch and open a pull request against `master`. Say what changed and why.
7. A reviewer reads the whole change. Every comment is resolved before merge.
8. The pull request is squashed and merged by a human. Delete the branch afterwards.

## Commits

- One logical change per commit, with a message that says what changed and why.
- Keep the repository's line endings (see `.gitattributes`): CRLF, except `*.sh`, which is LF.
- Do not commit build output (`bin/`, `build/`) or IDE files; `.gitignore` covers them.
- No emojis in code, comments, commit messages, documentation or pull requests.
