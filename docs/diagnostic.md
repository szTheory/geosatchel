# Pocket Color diagnostic profile

The authored cartridge boots from an original reset stub and takes the
INT4 path at the start of vblank. Its handler reads the A button and
changes the order of the scroll planes for the next visible frame.
A sprite sits between the planes. The same handler sends a command through
the sound mailbox and pulses Z80 NMI. The Z80 drives a stereo tone through
the T6W28 ports. The machine schedules instruction effects at instruction
boundaries and the renderer draws one line at a time. The profile covers
that bounded scene and a 512 KiB byte-program and sector-erase flash witness.

The native runner, source SDK consumer and relocated installed SDK
consumer run the same generated cart. The gate compares complete raster
and PCM digests across all three. It also checks the reset vector, IRQ stack
return, first vblank at tick 78,280, steady frame period of 102,485 ticks,
the overlapping RGB pixels, the sound mailbox timing and erased sector
boundaries independently of the digest. Delaying vblank by one tick must
trip the test for the first vblank edge.

The board map, graphics timings and selected flash geometry are based on
the [MAME Pocket driver](https://github.com/mamedev/mame/blob/6800daf6809eb5527ed9959767535b2f106775f8/src/mame/snk/ngp.cpp)
and its [graphics device](https://github.com/mamedev/mame/blob/6800daf6809eb5527ed9959767535b2f106775f8/src/mame/snk/k1ge.cpp).
The [Toshiba TLCS-900 family databook](https://bitsavers.trailing-edge.com/components/toshiba/_dataBook/1994_Toshiba_TLCS-900_16_Bit_Microcontroller.pdf)
describes the instruction families and interrupt stack behavior. The
[Z80 technical reference](https://is.umk.pl/~jacek/zx/faq/reference/z80reference.htm)
describes NMI timing and stack operations. The [T6W28 routing reference](https://github.com/mamedev/mame/blob/6800daf6809eb5527ed9959767535b2f106775f8/src/devices/sound/t6w28.cpp) describes the shared divider and port attenuation. The fixture bytes are generated
from the original source in `tests/make-fixtures.py`.

## libfuturo

This profile is distributed as a diagnostic build of the SDK. It applies
`sdk/geosatchel.patch` to the dispatcher from the pinned
[libfuturo revision](https://github.com/szTheory/libfuturo/tree/ee59aae281ff2d21a157c5aa2377197994fec559)
and compiles the same native machine objects into the SDK archive. The
package exports `libfuturo::libfuturo` for CMake consumers. The diagnostic
and upstream synthetic profiles are available. Use the public SDK header
with profile `geosatchel-ngpc-diagnostic-v1` and the default configuration
`ngpc-authored-reset`.

- Button bits 0–6 are Up, Down, Left, Right, A, B and Option. An advance
  samples them at entry, and a new cartridge resets pending input.
- A positive advance accepts one frame, RGB24 at 160 × 152 with a minimum
  480-byte stride, and a caller span for 1,602 interleaved stereo S16 samples
  at 48 kHz. It reports the actual sample count. A zero-work call returns no
  output and does no guest work.
- Bad record sizes, input masks, pointers or strides return
  `LF_INVALID_ARGUMENT`. Unsupported configurations and diagnostic images
  return `LF_UNSUPPORTED`. Oversize content and work return
  `LF_LIMIT_EXCEEDED`. Short output spans return `LF_BUFFER_TOO_SMALL`.
  Preflight rejections preserve live progress and caller buffers. A guest
  fault reports `LF_STOP_CORE_HALTED` with no completed frame or output.
- Load accepts a single authored cartridge span. A separate stock BIOS
  requires a future contract. Media import, export and snapshots are
  unavailable on this profile.

## libretro diagnostic

Configure with `-DGS_BUILD_LIBRETRO=ON` to build the shared core. It
negotiates XRGB8888 video, uses the machine's frame and audio rates, and
maps Option to RetroPad Start and the power switch to RetroPad Select. Do not
use Select as the frontend hotkey modifier or enable a Start+Select quit
combination for this core. A core override can scope both:

```
input_enable_hotkey_btn = "7"        # left stick click, SDL2 numbering
input_exit_emulator_btn = "6"        # with the modifier: quit
input_reset_btn = "nul"
input_quit_gamepad_combo = "0"
```
The harness exercises the authored
cartridge through the shared ABI. Stock firmware and retail cartridges
still require their own boot qualification.

## Separately loaded firmware

The build also generates `geosatchel-boot.bios` and `boot-witness.ngc` in
the fixtures directory. The original firmware starts at its reset vector,
sets a value in RAM and reads the entry address from the cartridge header
before jumping to it. It initializes the cartridge stack in work RAM.
The cartridge calls and returns through that stack, checks the startup
value and responds to A and Right while producing video and audio. The raw
Color route checks the firmware size, reset and cartridge entry addresses,
and cartridge mode. It accepts full 4 Mbit and 8 Mbit top-boot images and
uses the image size to identify and map the flash chip.

```sh
build/geosatchel-diagnostic --firmware build/fixtures/geosatchel-boot.bios \
    build/fixtures/boot-witness.ngc
```

For the libretro witness, place the generated firmware in the frontend's
system directory as `geosatchel-boot.bios`, then load `boot-witness.ngc`.
The existing one-file diagnostic still runs from its built-in reset stub.

The boot witness uses the [NGP cartridge header layout](https://fileformats.org/code/firmware/ngp/)
and the [TLCS-900/H instruction and condition tables](https://github.com/mamedev/mame/tree/6800daf6809eb5527ed9959767535b2f106775f8/src/devices/cpu/tlcs900).
The initial cartridge stack address follows the [independent NeoPop-based
boot implementation](https://github.com/libretro/beetle-ngp-libretro/blob/master/mednafen/ngp/TLCS-900h/TLCS900h_registers.c).

On Linux and macOS, the libretro adapter stores modified raw cartridge flash
in the frontend's save directory. The record binds the original cart digest,
profile and geometry, and verifies the payload digest before import. The
adapter flushes changes after a completed frame, using a temporary file and
atomic replacement. A missing save directory setting gives volatile play.
The SHA-256 implementation is built from the pinned Apache-2.0
[libfuturo source](https://github.com/szTheory/libfuturo/blob/ee59aae281ff2d21a157c5aa2377197994fec559/src/sha256.c).

## Probing a frame failure

The libretro log reports the first failed frame per load or reset. It
includes the native status, one-based frame number, guest tick and, for
a CPU fault, the CPU name, its program counter and the primary opcode.

Build with `-DGS_BUILD_LIBRETRO=ON` and testing enabled. Run
`build/adapters/libretro/gs-libretro-probe "$SYSTEM_DIRECTORY" "$CART_A" "$CART_B" build/fixtures/boot-witness.ngc`
to probe 180 calls per cartridge with Boot Witness as the final control.
Save access is disabled by default. Set `GS_PROBE_SAVE_DIRECTORY` to an
empty directory to isolate any saves from an existing frontend session.
The output labels cases by argument order without printing file paths.
Set `GS_PROBE_CALLS` to choose a run length from 1 through 36000.
Set `GS_PROBE_OPTION_RANGE=FIRST:LAST` to hold Option on those one-based
calls, including both endpoints. Set `GS_PROBE_POWER_AT` to hold Power
on one call and release it on the next. Set `GS_PROBE_INPUT` to
comma-separated `FIRST:LAST:BUTTON` ranges for `a`, `b`, `up`, `down`,
`left`, `right`, `option` or `power`. Ranges include both endpoints and can
overlap to hold multiple buttons. Omit the input settings for a run
with no buttons pressed.
Set `GS_PROBE_CAPTURE_DIRECTORY` to an existing private directory to write
the final frame for each case as an RGB PPM. The probe exits with an error
if it cannot capture a requested frame and refuses to overwrite a capture.
Set `GS_PROBE_CAPTURE_EVERY=N` to also write every Nth frame.
Set `GS_PROBE_AUDIO_FILE` to a new file to keep the run's audio as raw
48 kHz, 16-bit, little-endian stereo.
Keep private media and logs out of the source tree.

## Corpus sweep

`tools/sweep.py` runs every cartridge in a directory through the probe, one
process and one empty save directory each, pressing Power once and then A at
fixed calls:

```sh
cmake -S . -B .local/sweep/build -DCMAKE_BUILD_TYPE=Release -DGS_BUILD_LIBRETRO=ON
cmake --build .local/sweep/build --parallel
python3 -I tools/sweep.py --build .local/sweep/build \
    --system .local/sweep/system --carts .local/sweep/carts --out .local/sweep/results
```

`results.tsv` reports two things separately. `progress` says what the picture
did; `result` says whether 4200 calls finished without a load refusal or guest
fault. A cartridge can complete and still sit on a blank screen, so read the
`sheet-N.png` contact sheets, which show one row per cartridge in table order.
None of this shows that a game is playable. Keep the cartridges, firmware and
results under `.local/` or outside the checkout.
