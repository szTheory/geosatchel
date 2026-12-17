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
