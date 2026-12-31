# Using xenz

`xenz` builds and installs software from source recipes. It does not use
prebuilt binary package archives. Each package is prepared from its pinned
upstream source with `packagepatch`, built with the configured toolchain, and
installed into a target root.

This guide covers normal use. See [cli.md](cli.md) for every option and edge
case, [configuration.md](configuration.md) for configuration files, and
[package-index.md](package-index.md) for index and dependency metadata.

## Where files live

The default locations are:

| Path | Purpose |
| --- | --- |
| `/etc/xenz/xenz.conf` | System, repository, kernel, and package settings |
| `/etc/xenz/build/make.conf` | Compiler, flag, jobs, and feature settings |
| `/var/db/xenz/pkgs` | Synced recipe repository |
| `/var/db/xenz/index` | Synced package index repository |
| `/var/cache/xenz/pkgs` | Offline recipe and index snapshot |
| `/var/db/xenz/installed` | Installed package manifests |
| `/var/db/xenz/provided` | Markers for packages provided by the build environment |
| `/var/db/xenz/build` | Temporary package build and staging trees |
| `/var/db/xenz/build-env` | Saved build environment for each installed package |
| `/var/db/xenz/generations` | System generations and content snapshots |

Missing configuration files are created with built-in defaults on first use.
Set `XENZ_CONFIG` or `XENZ_MAKE_CONF` to use different configuration paths.

## Search packages

```sh
xenz pkg --search <query>
```

Search reads `/var/db/xenz/index/index.yml` when it exists, otherwise the
offline index under `/var/cache/xenz/pkgs`. The query is a case-insensitive
substring match over category, name, version, and description. Results print
one `category/name`, version, and description per line.

Use `--index-file <path>` to search a different index, for example during
recipe development:

```sh
xenz pkg --search nvidia --index-file ./index.yml
```

## Sync repositories

```sh
xenz sync
```

Sync reads `[repos].index` and `[repos].pkgs` from `/etc/xenz/xenz.conf`. It
clones missing repositories under `/var/db/xenz` and fast-forwards existing
clean clones with `git pull --ff-only`. If a clone has local changes, sync
stops instead of discarding them.

## Install and remove packages

```sh
xenz pkg --install <category/package> [--root=<path>] [--chroot]
xenz pkg --remove <category/package> [--root=<path>]
```

`--root` selects the root to modify. The default is `/`. For example, this
installs into a mounted disk:

```sh
xenz pkg --install sys-apps/less --root=/mnt/xenzmil
```

For an install, `xenz`:

1. Reads the package index for the target root (falling back to the configured
   offline snapshot).
2. Resolves both build and runtime dependencies. Dependencies already installed
   or marked as provided are skipped. Missing dependencies and dependency cycles
   are errors.
3. Installs packages in dependency order, with the requested package last.
4. Prepares each source tree with `packagepatch apply`.
5. Runs the recipe's build and install steps with `DESTDIR` pointing at a
   staging directory.
6. Copies staged files and symlinks into the target root and writes a manifest
   under `var/db/xenz/installed`.
7. Saves the build environment under `var/db/xenz/build-env` and removes any
   provided marker for that package.

A package that already has an installed manifest is reported as installed and
left unchanged. This makes it safe to rerun a package install loop after fixing
a build error.

`xenz pkg --remove` deletes files and symlinks listed in the installed manifest,
then removes the manifest and saved build environment.

### Provided markers

A marker under `var/db/xenz/provided/<category>/<name>` tells the dependency
resolver that a package is already available from the build environment. This is
used to break bootstrap cycles, for example when the seed compiler provides
GCC, binutils, and glibc before the native toolchain recipes are installed.
When the package is installed from its recipe, its marker is removed.

### Building inside the target root

By default, build and install commands run on the current system with the
toolchain configured in `make.conf`. Add `--chroot` to run them inside a private
mount namespace chrooted to the target root:

```sh
xenz pkg --install sys-apps/less --root=/mnt/xenzmil --chroot
```

This uses the target root's own compiler and libraries. It requires root
privileges and a shell in the target root. Invalid overlay paths that contain
`..` are rejected.

## Rebuild after configuration changes

```sh
xenz config --rebuild [--rebuild-specific-package=<category/package>]
```

This compares the current resolved build environment with the snapshot saved
for each installed package. It writes `/etc/xenz/build/build.env` and rebuilds
installed packages whose toolchain, flags, or options changed.
`--rebuild-specific-package` rebuilds one package even if its environment did
not change.

## Generations

```sh
xenz gen --list
xenz gen --create
xenz gen --rollback=<N> [--soft|--hard]
```

`--create` snapshots installed manifests, build environments, and
configuration into `/var/db/xenz/generations/gen-<N>`. File and symlink content
is stored once under `generations/objects` by content hash, so equal content is
not duplicated. `--list` shows each generation and its size. `--rollback`
activates an older generation; `--soft` keeps the previous active generation as
`saved-<timestamp>`, while `--hard` removes newer generations.

When a kernel is installed in the target root, `--create` and `--rollback` also
regenerate `/boot/initramfs-linux.img` with the configured initramfs tool and
rewrite `/boot/grub/grub.cfg` with one entry per generation. Each kernel
command line gets a `xenz.generation=<name>` marker, and the active generation
is the default GRUB entry. The generation's kernel release and base kernel
arguments are saved in `boot.env`. Boot updates for a target root other than
`/` need root privileges because the initramfs tool runs inside a chroot.

## Configuration

A minimal `/etc/xenz/xenz.conf` names the repositories and system settings:

```ini
[system]
hostname = "xenzbox"
init = "openrc"
init_sh = "/bin/dash"
user_sh = "/bin/bash"
initramfs = "dracut"

[repos]
index = "https://github.com/xyragen/xenzmil-index.git"
pkgs = "https://github.com/xyragen/xenz-pkg-repo.git"
local_iso_pkgs = "/var/cache/xenz/pkgs"
local_overlay = "/var/db/xenz/pkgs"

[kernel]
source = "https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git"
version = "6.18"
config = "/etc/xenz/kernel.config"
localmodconfig = false
strip_debug = false
```

`/etc/xenz/build/make.conf` sets the build toolchain and flags:

```ini
CC="/usr/bin/gcc"
CXX="/usr/bin/g++"
LD="/usr/bin/ld"
CFLAGS="-march=x86-64 -mtune=generic"
CXXFLAGS="-march=x86-64 -mtune=generic"
LDFLAGS=""
LTO=false
MAKEOPTS="-j4"
USE="-systemd"
```

`make.conf` overrides matching `[toolchain]` and `[flags]` values from
`xenz.conf`. Per-package settings use `[package."category/name"]` sections and
override global values. See [configuration.md](configuration.md) for the full
schema and defaults.

## Operating system installation

This document covers the package manager. For preparing a disk and installing
the XenzmilOS base system, follow the installation guide in the `xenzmil-os`
repository (`docs/quick-install.md`). That guide shows the exact `xenz` commands
needed during installation and links here for general package management.
