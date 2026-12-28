# xenz-util

This repository builds the unified C++20 `xenz` command used by XenzmilOS.
Package source preparation delegates only to `packagepatch apply`; build and
install execution belongs to `xenz`.

## Build

The build needs CMake, a C++20 compiler, libyaml, and the sibling `pakpatch`
checkout for the packagepatch integration test.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

## Implemented commands

`xenz pkg --search <query>` searches package metadata from local or explicit
YAML indexes. `--index-file <path>` can be repeated for development.

`xenz sync` reads repository URLs from `/etc/xenzmil/xenzmil.conf` and
fast-forwards clean index and package clones under `/var/db/xenz`.

The package configuration parser, dependency metadata, toolchain resolver, and
packagepatch `apply` runner are implemented as library components. Full package
installation, build chroots, generations, and ISO integration are still in
progress; the command does not claim those operations yet.

See `docs/cli.md`, `docs/configuration.md`, and `docs/package-index.md` for the
current command and metadata behavior.
