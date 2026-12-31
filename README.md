# xenz-util

This repository builds `xenz`, the package manager and system tool for
XenzmilOS. It is a C++20 command that reads package recipes from
`xenz-pkg-repo`, searches package indexes from `xenzmil-index`, prepares
sources with `packagepatch apply`, builds packages from source, and installs
them into a target root.

This repository documents the package manager only. It does not contain
operating system installation steps. For installing XenzmilOS on a disk, see
the `xenzmil-os` repository and its `docs/quick-install.md`.

## Documentation

- [docs/usage.md](docs/usage.md) - practical guide to searching, syncing,
  installing, removing, rebuilding, and managing packages.
- [docs/cli.md](docs/cli.md) - command reference and exact behavior.
- [docs/configuration.md](docs/configuration.md) - `/etc/xenz/xenz.conf`,
  `/etc/xenz/build/make.conf`, build environment resolution, and package
  metadata parsing.
- [docs/package-index.md](docs/package-index.md) - package index and dependency
  metadata format.

## Quick start

Search for a package:

```sh
xenz pkg --search <query>
```

Update the configured package and index repositories:

```sh
xenz sync
```

Build and install a package into the current root:

```sh
xenz pkg --install sys-apps/nano
```

Build and install into a mounted target root:

```sh
xenz pkg --install sys-apps/nano --root=/mnt/xenzmil
```

Remove an installed package:

```sh
xenz pkg --remove sys-apps/nano
```

## Build and test

The build needs CMake, a C++20 compiler, libyaml, and the sibling `pakpatch`
checkout for the packagepatch integration test.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The resulting binary is `build/xenz`.
