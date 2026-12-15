# Local Pocket Color web player

This standalone host adapts the [libfuturo reference web player at the
Geosatchel SDK pin](https://github.com/szTheory/libfuturo/tree/ee59aae281ff2d21a157c5aa2377197994fec559/examples/web-player).
The upstream example is Apache-2.0, as is this adaptation. See the
[license](../../LICENSE). The host uses the public libfuturo header and
links the installed Geosatchel archive. It carries no firmware or games.

## Build and run

Use the upstream Emscripten 7.0.0 toolchain. The tested Docker image is
`emscripten/emsdk:7.0.0@sha256:6bd7aef93408b10bf7b36642cb7c91119b302f720b9ec2d20439f73cf07fe894`
for Linux amd64. Run these commands from the Geosatchel checkout in a shell
with that toolchain active.

```sh
work=$(mktemp -d)
emcmake cmake -S . -B "$work/core" -DGS_BUILD_LIBFUTURO=ON \
  -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$work/core" --target libfuturo
cmake --install "$work/core" --prefix "$work/staged-sdk"
mv "$work/staged-sdk" "$work/sdk"
emcmake cmake -S sdk/web-player -B "$work/player" \
  -DSDK_PREFIX="$work/sdk" -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/player"
```

With Node on the browser's machine, serve the output on IPv4 loopback.

```sh
node sdk/web-player/serve.mjs --dir "$work/player/assets" --port 4173
```

Open `http://127.0.0.1:4173/` in a dedicated browser profile. Use that same
profile and URL when returning to a save. Select a 64 KiB Pocket Color
firmware and a full 4, 8, 16 or 32 Mbit cartridge, then select **Start
session**. Arrow keys move, Z is A, X is B, and Enter is Option. The game
screen receives keyboard focus on Start or Resume.

Select **Save progress** and wait for **Progress saved** before leaving.
On the next page load select the same two files again. **Saved progress
restored** appears before Start if the save was accepted. The browser keeps
progress in IndexedDB for that origin. A refused record disables saving for
that session. Reload to retry. If another tab committed a newer revision,
reload to pick up that revision before saving again.

Keep the firmware, carts and saves outside the served assets directory.
Stop the server with Ctrl-C. Remove the temporary build directory when
finished.

## Qualification

The host uses the `geosatchel-ngpc-diagnostic-v1` profile with the
`ngpc-package-boot` configuration and the original GSPK and GSSV formats.
It keys saves on the full boot package digest, including the firmware and
cartridge, and validates the save digest before importing. The boot files
stay in the browser session. The server serves only the player assets.

Generate the authored fixtures with
`python3 tests/make-fixtures.py "$work/fixtures"`. Use
`geosatchel-boot.bios` with `boot-witness.ngc` to check controls, video
and audio. Use the same firmware with `progress-witness.ngc` to check
progress. With the game screen focused, press Z to write the flash witness
and turn the background red. Save explicitly, reload the page and reselect
the two files. The restored witness should display red after Start.
