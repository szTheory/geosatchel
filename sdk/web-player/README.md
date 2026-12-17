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

## Installed Mac bundle

The installed bundle is an unpacked, user-local application. It requires
Node.js 22 or later and the installed Google Chrome app. It contains the
player assets, a loopback-only host, the launcher and this documentation; it
does not include firmware, cartridges, saves or playtest evidence.

After building the assets above, package and install the identified build:

```sh
node sdk/web-player/install-macos.mjs package \
  --assets "$work/player/assets" \
  --output "$work/Geosatchel Pocket Color A" \
  --label 2026.12.15-a
node sdk/web-player/install-macos.mjs install \
  --bundle "$work/Geosatchel Pocket Color A"
```

The package command prints the build ID. The sorted file inventory, SHA-256
digests, label and build ID are also in `manifest.json`. The ID is derived
from the canonical JSON bytes of the label and inventory. Build a second
package with a different label to identify an update:

```sh
node sdk/web-player/install-macos.mjs package \
  --assets "$work/player/assets" \
  --output "$work/Geosatchel Pocket Color B" \
  --label 2026.12.15-b
"$HOME/Applications/Geosatchel Pocket Color/install-macos.mjs" update \
  --bundle "$work/Geosatchel Pocket Color B"
```

To return to the previous build, run:

```sh
"$HOME/Applications/Geosatchel Pocket Color/install-macos.mjs" rollback
```

Double-click `Play Pocket Color.command` in
`~/Applications/Geosatchel Pocket Color` to launch the installed player in
Chrome. The launcher uses the Node executable recorded at installation, so
Finder does not need a shell PATH. The default origin is
`http://127.0.0.1:4173/`. A different port can be selected only during a fresh
installation with `--port`; updates, rollback and relaunch retain the
installed port and origin.

The dedicated Chrome profile lives at
`~/Library/Application Support/Geosatchel/Pocket Color/Chrome`, outside the
replaceable install payload. Keep that profile when updating or rolling back:
the browser stores progress in IndexedDB for the fixed origin. Each launch
validates and snapshots one complete build before it starts the local server.
Published build folders remain available to live hosts and rollback.

In the installed player, select the local 64 KiB firmware and full cartridge,
choose **Start session**, and select **Save progress**. Wait for **Progress
saved**, then quit the dedicated Chrome window and launcher normally before
relaunching. Re-select the same files; **Saved progress restored** confirms
the browser accepted the record before starting the game.

If launch reports a port conflict at the configured origin, another process
owns that exact loopback port. Close the application using the printed
origin, then double-click the launcher again. The failed launch does not start
Chrome or change the selected build or profile.

For isolated testing, `install` also accepts `--root DIR` and
`--data-root DIR`. `--data-root` is the parent of the `Chrome` profile. Keep
the install and profile paths separate; an existing nonempty Chrome profile
without the Geosatchel ownership marker is refused. Initial installation
never replaces an existing directory. Use the installed `update` and
`rollback` commands to switch builds.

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
