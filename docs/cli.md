# Xenz command line

The `xenz` command implements package search, package installation and removal,
build environment reconciliation, repository sync, and generation rollback.

For common workflows, see [usage.md](usage.md). For installing the XenzmilOS
operating system, see the `xenzmil-os` repository and its installation guide.

## Package search

```sh
xenz pkg --search <query>
```

By default it reads the synced index at `/var/db/xenz/index/index.yml` when
that file exists, otherwise the configured local ISO index at
`[repos].local_iso_pkgs/index.yml`. Only one default index is searched, so a
package is not printed twice. Each matching package is printed as
`category/name`, version, and description separated by tabs. Search is an
ASCII case-insensitive substring match across category, package name, version,
and description. A query with no matches prints `No packages found.`.

For development and alternate repositories, one or more explicit indexes can
be supplied:

```sh
xenz pkg --search nvidia --index-file ./index.yml
```

## Package install and remove

```sh
xenz pkg --install <category/package> [--root=<path>] [--chroot]
xenz pkg --remove <category/package> [--root=<path>]
```

`--root` selects the target root directory. The default is `/`. For example,
`--root=/mnt/xenzmil` installs into a manually mounted target system.

Install reads `var/db/xenz/index/index.yml` under the target root when it
exists, otherwise the configured local ISO index at
`[repos].local_iso_pkgs/index.yml` or `var/cache/xenz/pkgs/index.yml` under
the target root. It resolves both build and runtime dependencies from the
schema 2 dependency lists. A
dependency is satisfied when `var/db/xenz/installed/<category>/<name>` exists
or when `var/db/xenz/provided/<category>/<name>` marks it as supplied by the
build environment; satisfied dependencies are skipped and may be absent from
the index. Missing other dependencies and dependency cycles are errors.
Packages are installed in dependency order, with the target package last. A
target package that already has an installed manifest is reported as already
installed and left unchanged.

For each package, install reads the recipe at
`var/db/xenz/pkgs/<category>/<name>/pkg_config.yml`. When `[repos].local_overlay`
is set and contains `<category>/<name>/pkg_config.yml`, that recipe replaces the
recipe under the target root. If the recipe is not present under the target
root, install falls back to `[repos].local_iso_pkgs` and then to
`var/cache/xenz/pkgs` under the target root, so the live image works before the
first sync. Invalid overlay paths that contain `..` are
rejected. Install runs `packagepatch apply`
into a temporary build tree under `var/db/xenz/build`, loads the `build`
section, and runs `build.steps` then `build.install_steps` with `/bin/sh -c`.
Build commands use the toolchain and flag environment from
`/etc/xenz/xenz.conf` and `/etc/xenz/build/make.conf`. Missing default files
are created with built-in defaults on first use;
otherwise defaults are used. Set `XENZ_CONFIG` to read a different main
configuration file and `XENZ_MAKE_CONF` to read a different make.conf. `DESTDIR` points to a
staging directory. After the install steps succeed, staged files and symlinks
are copied into the target root and recorded in
`var/db/xenz/installed/<category>/<name>`; a provided marker for that package
is removed. Staging and build trees are removed.

Remove reads that installed file manifest and deletes the recorded files and
symlinks. A package that is missing from the index or has no installed manifest
returns status 1.

Both commands accept `--root=<path>` and `--root <path>`. Invalid package
identifiers and unknown options return status 2.

`--chroot` runs `build.steps` and `install.steps` inside a chroot of the
target root instead of on the host. It requires root privileges and a target
root with `/bin/sh` or `/usr/bin/sh`. The build uses a private mount namespace;
host `/dev`, `/proc`, and `/sys` are bind mounted inside the chroot, and
`DESTDIR` is the staged directory path inside the chroot. The target root's
own compiler and tools are used because the host filesystem is not visible.
Missing privileges or a missing shell return status 1. Source preparation with
`packagepatch` still runs on the host. `xenz config --rebuild --chroot` uses
the same chroot build path for rebuilt packages.

## Configuration rebuild

```sh
xenz config --rebuild [--rebuild-specific-package=<category/package>]
```

Reads `/etc/xenz/xenz.conf`, or the file named by `XENZ_CONFIG`, overlays
`/etc/xenz/build/make.conf` or the file named by `XENZ_MAKE_CONF`, resolves the
effective toolchain, flag, and `USE` environment for the system or for one
package override, and writes `/etc/xenz/build/build.env` as `KEY=VALUE` lines.
`XENZ_ROOT` selects another target root for the environment file and installed
packages; the default is `/`.

The command reads installed package manifests under
`var/db/xenz/installed` and compares each package's resolved build environment
with the snapshot saved at `var/db/xenz/build-env/<category>/<name>` when the
package was installed. Packages whose toolchain, flags, or options changed are
rebuilt from their recipe with the same staging, manifest, and snapshot flow
as `xenz pkg --install`. `--rebuild-specific-package` rebuilds only that
installed package, even when its saved environment is unchanged. A missing or
invalid configuration, unknown package, missing recipe, or failed build returns
status 1.

## Repository sync

```sh
xenz sync
```

It reads `[repos].index` and `[repos].pkgs` from
`/etc/xenz/xenz.conf`, then manages clones under `/var/db/xenz/index` and
`/var/db/xenz/pkgs`. Missing repositories are cloned into a temporary sibling
and renamed into place. Existing clean clones use `git pull --ff-only`;
uncommitted or untracked local changes are preserved and cause the sync to
stop. Each repository is updated independently, so the first may have advanced
if the second update fails. Git's interactive credential prompts are disabled
for this command.

## Generations

Generations live under `/var/db/xenz/generations` by default. The environment
variable `XENZ_GEN_DIR` overrides that path, which is useful for tests.

```sh
xenz gen --list
xenz gen --create
xenz gen --rollback=<N> [--soft|--hard]
xenz gen --rollback <N> [--soft|--hard]
```

`--create` snapshots the installed package manifests, build environment
snapshots, boot metadata, and configuration from the target root (`XENZ_ROOT`, default `/`)
into the next `gen-<N>` directory. File and symlink content referenced by the
manifests is stored once under `generations/objects` by content hash, with
full content comparison before reuse, so equal content is deduplicated. The
file list and object mapping are written to `files.manifest`. The new
generation becomes `active` and `current`. Missing files are counted and
skipped.

Each generation `gen-*` is a directory. `--list` prints each generation name,
`active` or `inactive`, and its recursive file size in bytes. The active name
is stored in the `current` file.

`--rollback=<N>` counts back `N` generations from the newest and selects that
directory; a count larger than the available generations selects the oldest.
The selected generation is copied to `active` through a temporary directory and
`current` is updated. `--soft` first copies the previous `active` directory to
`saved-<timestamp>` so the state is kept, and keeps newer generations.
`--hard` discards newer generation directories after activation. Missing
generations and missing targets return status 1.

When the target root has `/boot/vmlinuz-linux`, generation changes also update
the boot configuration. `--create` records the kernel module release and base
kernel arguments in `boot.env` inside the generation, regenerates
`/boot/initramfs-linux.img` with the configured `system.initramfs` tool
(`dracut` by default), and rewrites `/boot/grub/grub.cfg` with one menu entry
per stored generation. Every entry adds a `xenz.generation=<name>` marker to
the kernel command line, and the active generation is the GRUB default. The
EFI menu copies under `/boot/efi/EFI/BOOT/grub.cfg` and
`/boot/efi/EFI/XenzmilOS/grub.cfg` are updated when their directories exist.
Base kernel arguments are read from the existing GRUB `linux` line, or from the
root entry in `/etc/fstab` when no GRUB line exists; old generation markers are
removed before the new marker is added. `--rollback` regenerates the initramfs
for the selected generation's recorded kernel release, or for the current
kernel when the generation has no `boot.env`, and points the GRUB default at
that generation.

Initramfs regeneration for a target root other than `/` runs the tool inside a
chroot and requires root privileges. A missing initramfs tool, an unknown
kernel release, or a failed initramfs command stops generation creation or
rollback with status 1; a failed `--create` boot update removes the new
generation directory. Roots without `/boot/vmlinuz-linux` skip boot updates.

Exit codes: 0 on success, 1 on runtime or validation failure, 2 on invalid
command syntax.
