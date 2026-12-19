# geosatchel authored preview

This Linux x86_64 libretro package runs two original Pocket Color test
cartridges. It is built for trying the emulator's authored path on a
Steam Deck. Stock firmware, commercial cartridge compatibility and
Steam Deck frontend behavior are unqualified.

Verify the files with `sha256sum -c SHA256SUMS` from the extracted directory.

1. Put `geosatchel_libretro.so` and `geosatchel_libretro.info` in the
   frontend's core directory.
2. Copy the package's `geosatchel-boot.bios` to the frontend's configured
   system directory. This is original project firmware.
3. In RetroArch, use **Load Core** and select geosatchel, then use
   **Load Content** to open either supplied `.ngc` file with that core.
4. In `boot-witness.ngc`, use A and Right to change the sprite and listen
   for the tone. In `progress-witness.ngc`, press A to change the screen
   from black to red, close content, then reload it. With a writable
   frontend save directory configured, the screen should open red.

The core writes one `geosatchel-<content SHA-256>.gsf` file per modified
raw cart in the configured save directory. Cartridge files are read-only
inputs. To roll back, unload the core and remove the core,
`geosatchel_libretro.info` and the authored firmware files installed above.
Keep the saves if you want to preserve
test progress. You can remove the preview cartridge files independently.

Use `SOURCE.txt` and `SHA256SUMS` to identify the exact files when
reporting a result. Describe the frontend and observed behavior you chose
to test.
