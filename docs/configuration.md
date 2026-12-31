# Configuration

Xenz reads two configuration files:

- `/etc/xenz/xenz.conf` holds system, repository, kernel, and per-package settings.
- `/etc/xenz/build/make.conf` holds build settings: compiler paths, compiler
  flags, linker flags, LTO, jobs, and feature flags. It overrides the matching
  `[toolchain]` and `[flags]` values from `xenz.conf`. Missing default files
  are created on first use.

Set `XENZ_CONFIG` to read a different main file and `XENZ_MAKE_CONF` to read a
different `make.conf`. When the default paths are missing, `xenz` creates
`/etc/xenz/xenz.conf` and `/etc/xenz/build/make.conf` with these defaults. The
old `/etc/xenzmil/xenzmil.conf` path is no longer read.

## xenz.conf

The parser is strict and deterministic. It accepts one setting per line, `#`
comments, double quoted strings, booleans, positive decimal `jobs`, and arrays
of quoted strings. Unknown sections and keys, repeated sections or keys,
malformed values, and invalid package names are rejected with a source and
line number.

Supported sections are `[system]`, `[repos]`, `[toolchain]`, `[kernel]`,
`[flags]`, and `[package."category/name"]`. The parser supplies these defaults:
OpenRC, `/bin/dash`, `/bin/bash`, dracut, gcc, g++, ld, LTO disabled, and one
build job. `system.init` accepts `openrc`, `runit`, `s6`, or `dinit`. Shell
paths must be absolute. `system.initramfs` names the tool that regenerates
`/boot/initramfs-linux.img` during generation boot updates; the default is
`dracut`.

Example:

```ini
[system]
hostname = "xenzbox"
init = "openrc"
init_sh = "/bin/dash"
user_sh = "/bin/bash"
initramfs = "dracut"

[repos]
index = "https://example.invalid/xenzmil-index.git"
pkgs = "https://example.invalid/xenz-pkg-repo.git"
local_iso_pkgs = "/var/cache/xenz/pkgs"
local_overlay = "/var/db/xenz/pkgs"

[kernel]
source = "https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git"
version = "6.12"
config = "/etc/xenz/kernel.config"
localmodconfig = false
strip_debug = false

[package."drivers/wayland-nvidia"]
cc = "gcc"
cflags = "-O2 -pipe"
flags = ["wayland", "vulkan"]
version = "560.12"
```

## make.conf

`/etc/xenz/build/make.conf` uses shell-style `KEY="value"` or `KEY='value'`
lines. `#` starts a comment. Supported keys:

- `CC`, `CXX`, `LD`: compiler and linker commands.
- `MARCH`: value passed as `-march=<value>`.
- `CFLAGS`, `CXXFLAGS`, `LDFLAGS`: compiler and linker flags.
- `LTO`: `true`/`false`, `yes`/`no`, or `1`/`0`. Enabled LTO adds `-flto`.
- `MAKEOPTS`: job count, for example `-j8` or `--jobs=8`.
- `USE`: space-separated feature flags, using `flag` and `-flag` forms. A flag
  replaces a global flag with the same name.

Example:

```sh
CC="gcc"
CXX="g++"
LD="ld"
MARCH="x86-64"
CFLAGS="-O2 -pipe"
CXXFLAGS="-O2 -pipe"
LDFLAGS=""
LTO=false
MAKEOPTS="-j8"
USE="wayland pipewire -systemd"
```

## Build environment

`resolveBuildEnvironment(config, packageName, packageBuildEnv)` constructs the
environment for package build commands. It starts with entries from the
package's `build.env`, then writes the effective `CC`, `CXX`, `LD`, `CFLAGS`,
`CXXFLAGS`, `LDFLAGS`, `LTO`, `MAKEFLAGS`, and `USE` values from the system
configuration and `make.conf`. Package toolchain values replace the
corresponding global value. `march` and enabled LTO append their compiler and
linker options. Package feature flags are applied after global flags; the
package setting for the same feature replaces the global one. The resolved
`USE` value is a space-separated list, and `MAKEFLAGS` is set to `-j<jobs>`.

The package preparation API in `src/pkg/packagePatch.hpp` invokes only
`packagepatch apply --config <pkg_config.yml> --workdir <build_dir>`. It uses
`execvp`, so paths are passed as individual arguments and are not interpreted
by a shell. The child exit status is returned to the caller. Package build and
install commands remain outside this API.

`src/pkg/packageConfig.hpp` parses the package build fields after preparation.
It accepts the canonical nested `build` mapping and packagepatch's supported
top-level aliases, checks environment names and scalar values, rejects
conflicting aliases and unknown build keys, and prevents `build.workdir` from
escaping the prepared source tree. YAML syntax is parsed with libyaml. The
complete package schema and patch validation still happen in `packagepatch
apply` before this parser is used.

`xenz pkg --install` saves the resolved build environment for each package at
`<root>/var/db/xenz/build-env/<category>/<name>`. `xenz config --rebuild`
compares that snapshot with the resolved environment from the current config
and rebuilds affected installed packages. `xenz config --rebuild` also writes
`/etc/xenz/build/build.env`. `xenz pkg --remove` deletes the snapshot with the
package manifest.

Build and run the parser tests with:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```
