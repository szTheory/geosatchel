# geosatchel

A portable-C emulator project for the SNK Neo Geo Pocket and Neo Geo Pocket
Color handhelds.

The first planned release targets a playable Pocket Color slice. The original
monochrome Pocket has a separate qualification path. Native libfuturo
integration and a libretro core are early project goals.

## Authored Pocket Color diagnostic

Run `tools/check.sh` on Linux or macOS with a C11 compiler, CMake 3.20+,
Python 3, and `patch`. The gate downloads and verifies a pinned public
libfuturo source archive, builds the native runner and SDK profile, and checks
a separate consumer against the relocated SDK install.

To run the native diagnostic directly:

```sh
cmake -S . -B build
cmake --build build
build/geosatchel-diagnostic build/fixtures/color-diagnostic.ngc
```

The original fixture and reset stub exercise a bounded TLCS-900/H and Z80
instruction subset, one input-controlled K2GE priority change, and one PSG
tone path. Tests cover a single 512 KiB top-boot flash layout. Stock firmware
boot, commercial cartridges, and persistent saves are outside this diagnostic
profile. The SDK archive contains the upstream synthetic canary and
`geosatchel-ngpc-diagnostic-v1` and uses one diagnostic cartridge span per load.

See the [diagnostic profile](docs/diagnostic.md) for the exact guest and SDK behavior.

## Install

The one-line installer downloads `install.sh` from the latest release, verifies
the archive against the release `SHA256SUMS`, and installs the core,
`geosatchel_libretro.info` and the authored `geosatchel-boot.bios` firmware
into `~/.local/share/geosatchel`:

```sh
curl -fsSL https://github.com/szTheory/geosatchel/releases/latest/download/install.sh | sh
```

Pass `--version vX.Y.Z` to pin a release instead of the latest one, and set
`GS_INSTALL_DIR` to change the destination directory. Linux x86_64 and macOS
arm64 are supported; the Windows archive is downloaded by hand.

The installer writes `~/.local/share/geosatchel/receipt.json` (or
`$GS_INSTALL_DIR/receipt.json`) as its last step, so a partial install never
looks complete. The receipt records the release tag, the source commit, the
installed core digest as `core_sha256`, the launcher pin, and a SHA-256 for
every installed file. The receipt uses the Python 3 standard library, which the
installer requires. The installer only writes under the install directory; it
never reads, writes or deletes saves, states or ROMs.

To check an install without changing it, download the same script and run it
with `--check`. Releases from `v0.21.0` onward serve the receipted installer at
`releases/latest/download/install.sh`; the check flow below downloads from
`main` so it also works against an older release:

```sh
curl -fsSL https://raw.githubusercontent.com/szTheory/geosatchel/main/install.sh -o install.sh
sh install.sh --check
```

`--check` reports `up to date`, `update available` or `unknown` from the
receipt, the installed files and `releases/latest`, and leaves the install
directory byte-for-byte unchanged.

Each install over a valid receipt first saves the current files under
`previous/` and the current receipt as `receipt.previous.json`, so there is one
rollback level. To undo the last install:

```sh
sh install.sh --rollback
```

`--rollback` verifies the previous receipt and every saved file, restores the
core, `.info`, authored firmware and the recorded launcher pin byte-for-byte,
then removes `previous/` and `receipt.previous.json`. It uses no network and
never touches saves, states or ROMs.
