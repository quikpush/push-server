# QuikPush Push Server

The core push server for QuikPush. It receives push messages as JSON.

## Status

Early development. The executable does nothing yet, and the JSON format has not
been defined.

## Build

Needs Git, CMake 3.20 or newer and a C++23 compiler. Dependencies come from
[vcpkg](https://vcpkg.io/), which the script sets up if `VCPKG_ROOT` is not set.

```
bootstrap.bat          (Windows)
./bootstrap.sh         (Linux)
cmake --build build
```

The executable goes to `bin/`. See [CONTRIBUTING.md](CONTRIBUTING.md) before you
make a change, and [SECURITY.md](SECURITY.md) to report a vulnerability.

## Docker

CI publishes a Linux x64 image to Docker Hub. `latest` follows `master`, and each
release has a tag such as `v0.1.0`.

```
docker run --rm quikpush/push-server:latest
```

The `Dockerfile` copies `bin/pushserver` instead of compiling it. To build the image
yourself, build the server on Ubuntu 24.04 first, then run
`docker build -t pushserver .`.

## License

Copyright (C) 2026 Michael Filion and contributors

Licensed under the [GNU Affero General Public License v3.0](LICENSE)
(`AGPL-3.0-only`), with an additional attribution term in [NOTICE](NOTICE).

In short:

- Commercial use is allowed.
- The attribution in `NOTICE` must be preserved.
- If you distribute a modified version, or let users interact with one over a
  network, you must offer those users its complete source code under the same
  license.

This summary is for convenience only. `LICENSE` and `NOTICE` are the binding
terms.
