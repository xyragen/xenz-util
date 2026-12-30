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

`xenz sync` reads repository URLs from `/etc/xenz/xenz.conf` and
fast-forwards clean index and package clones under `/var/db/xenz`. The build
settings in `/etc/xenz/build/make.conf` override the toolchain and flags.

`xenz pkg --install` and `xenz pkg --remove` resolve schema 2 dependencies, run
`packagepatch apply` plus the recipe build and install steps into a staged
`DESTDIR`, install staged files into the target root, and track installed
files for removal. With `--chroot`, build and install steps run inside a
private mount namespace chrooted to the target root, so the target compiler
and libraries are used. Recipes in the configured `[repos].local_overlay` override
recipes under the target root. `xenz config --rebuild` writes the resolved
build environment to `/etc/xenz/build/build.env`. `xenz gen --create`, `xenz gen
--list`, and `xenz gen --rollback` manage generations under
`/var/db/xenz/generations`.
Build chroots, package archives, kernel and GRUB generation integration, and
ISO wiring are still in progress; see `docs/cli.md` for exact behavior.

See `docs/cli.md`, `docs/configuration.md`, and `docs/package-index.md` for the
current command and metadata behavior.
