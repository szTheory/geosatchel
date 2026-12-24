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
return, first vblank at tick 78,280, a short first call of 78,280 ticks and
then calls of 102,485 ticks,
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
- A frame ends just after the last visible line is drawn, so a button held at
  entry is read by the game at the vblank that opens the call and shows in that
  call's picture. The first call after a load or reset is therefore short
  (78,280 ticks, 611 samples, silent) and later calls take 102,485 ticks.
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
- Load accepts a single authored cartridge span. Configuration
  `ngpc-package-boot` instead takes one boot package: `GSPK`, version 1, the
  firmware length (65,536) and the cartridge length as little-endian 32-bit
  words, then the firmware, then a full 4, 8, 16 or 32 Mbit cartridge image.
  A bad header, a wrong length or trailing bytes return `LF_INVALID_ARGUMENT`,
  more than 16 + 65,536 + 4 MiB returns `LF_LIMIT_EXCEEDED`, and a cartridge
  size the machine refuses returns `LF_UNSUPPORTED`. A refused load leaves the
  instance ready for another. The package carries the firmware, so a host must
  hold rights to the firmware it packs.
- A package load also enables media copy and import, as one span named
  `geosatchel-ngpc-save-v1`: `GSSV`, version 1, flags (bit 0 says a console
  state is stored) and the flash length as little-endian 32-bit words, then
  16,739 bytes of console state (zeros when not stored), then the cartridge's
  flash image. The extent is 16 + 16,739 + the cartridge size. A copy never
  disturbs the running machine: the console state comes from switching off a
  copy of it, and is left out when that does not finish. Package behavior
  revision 2 increments `guest_generation` once per completed frame with a
  flash change, a change to the settings bytes covered by the stock firmware
  checksum, or a guest write that changes a clock register. A successful
  import also increments it. Copy and automatic clock ticks leave the token
  alone. Copy on exit to capture the latest clock and powered-off state.
  Import is allowed after a package load and before the first positive advance
  completes. A wrong identity returns
  `LF_UNSUPPORTED`, a bad span returns `LF_INVALID_ARGUMENT` and changes
  nothing, and an accepted one restores the console, swaps in the flash and
  powers on so the firmware starts the cartridge without first-time setup.
  The host owns where the bytes are written and should replace them
  atomically. Media copy and import are available for the Color boot
  package. The SDK diagnostic configurations offer bounded frames.

## Original Pocket authored diagnostic

Select the K1GE model with `gs_load_original_diagnostic` or the runner's
`--original-firmware` option. The loader accepts a 64 KiB authored firmware
with the `GSK1` version 1 marker and a 4 Mbit `GSDI` version 1 cartridge
marked for Original Pocket. It checks the firmware reset vector and
cartridge geometry before copying the pair. The Color routes refuse the
Original Pocket diagnostic.

Build with the default test fixtures enabled and run:

```sh
cmake -S . -B build
cmake --build build
build/geosatchel-diagnostic --original-firmware \
  build/fixtures/original-diagnostic.bios build/fixtures/original-diagnostic.ngp
```

The cartridge checks that the firmware reached it through the reset vector.
At (32, 32), the first frame shows the plane's reset palette level 7
(black). Holding A moves a sprite at level 1 (`#dbdbdb`) in front of the
plane, and releasing A restores the black pixel. A second tile at (48, 32)
stays at level 3 (`#929292`). The renderer maps K1GE's eight shade levels
to RGB24. SNK specifies the reset palette and a 515-clock line, 199-line
frame, and 152 visible lines. The native runner ends the first call after
78,280 ticks and subsequent calls each advance by 102,485 ticks. The first
frame is silent and the VBlank handler starts a 500 Hz tone via the Z80.
[SNK K1GE reference](https://neogeopocket.es/articles/desarrollo-docs/k1ge-technical-reference/) ·
[SNK register table](https://neogeopocket.es/articles/desarrollo-docs/k2ge-resolution/)

For libfuturo use profile `geosatchel-ngpc-diagnostic-v1` and configuration
`ngp-authored-diagnostic` with the same version 1 `GSPK` envelope and authored
pair. This configuration exposes input, video, audio and frame stepping.
`tools/check.sh` checks the native ticks and compares full RGB24 and stereo
PCM fingerprints from the native runner, source SDK consumer and an
independent build of the consumer against the relocated installed SDK.
The qualified route covers the generated firmware and cartridge.

## libretro diagnostic

Configure with `-DGS_BUILD_LIBRETRO=ON` to build the shared core. It
negotiates XRGB8888 video and uses the machine's frame and audio rates.
The pad maps to the console as follows:

| RetroPad | Pocket | Note |
| --- | --- | --- |
| D-pad, A, B | stick, A, B | |
| Start | Option | passed on at once, like any button |
| Select | nothing | pressed with Start it suppresses both Option and Power |
| R3 | Power | change or disable with the core option |

Start+Select is free for the frontend's quit chord. While Select is held the
game sees neither Option nor Power. If Start goes down a few frames before
Select, the game sees Option until Select joins. A core override can enable
the chord:

```
input_quit_gamepad_combo = "4"       # Start+Select
quit_press_twice = "false"
```

### Save states and run-ahead

The core supports save states. A state holds the whole machine, including
cartridge flash, and loads only into the same build with the same firmware and
cartridge. Loading a state that changes flash also rewrites the flash save, so
loading an old state rolls in-game progress back to it. Before the first load
of a session the core copies the flash save and console settings to files
ending in `.before-state`.

Once a frontend uses states, a flash write reaches disk after flash has been
still for 60 calls, about a second, or when the game is closed. This keeps
writes made by discarded run-ahead frames off disk.

Games take several frames to react to a button. RetroArch's run-ahead uses
save states to hide some of them. These override settings remove two frames:

```
run_ahead_enabled = "true"
run_ahead_frames = "2"
run_ahead_secondary_instance = "false"
```

Each frame of run-ahead runs the machine once more per displayed frame. The
frontend holds the cached input for the speculative frames, so a one-frame tap
is seen as `N + 1` frames of press. Keep `N + 1` below the game's own delay
(measured in calls, not milliseconds). Two is safe for the measured routes:
R-1, Sonic and Metal Slug have delays of 6, 6 and 5 calls. A higher value
stretches short taps into reactions and can make motion skip; lower it if that
happens.

`tests/libretro-runahead.c` proves the rule with authored fixtures. A held
press is a pure video/PCM shift; a tap is unchanged while `N + 1 < d` and is
stretched once `N + 1 == d`; a discarded speculative flash write leaves the
original save byte; and a secondary instance writes nothing. Run it with
`ctest -R runahead`.

### Run-ahead response

The public `lag6-witness.ngc` fixture answers a held A six frames after the
press with the authored BIOS, and four frames with two frames of run-ahead. The
probe measures the response as a per-frame picture digest against an idle run,
so the fixture's black idle picture still registers a change. Run it against
the published `v0.22.0` macOS core:

```sh
tmp=$(mktemp -d)
gh release download v0.22.0 --pattern geosatchel-libretro-macos-arm64.tar.gz --dir "$tmp"
tar xzf "$tmp/geosatchel-libretro-macos-arm64.tar.gz" -C "$tmp"
python3 -I tests/make-fixtures.py "$tmp/fixtures"
build/adapters/libretro/gs-libretro-probe \
    --core "$tmp/geosatchel-libretro-macos-arm64/geosatchel_libretro.dylib" \
    --firmware "$tmp/fixtures/geosatchel-boot.bios" \
    --buttons a --start 40 --offsets 1 --hold 12 --ahead 0,2 --require-measured \
    "$tmp/fixtures" "$tmp/fixtures/lag6-witness.ngc"
```

The run exits 0 and reports `"found0":{"a":[6]}` and `"found2":{"a":[4]}`. The
recorded digests are the core
`e1ac7d5f939950da9c548886c1d8d55b1ccb7e935ce0311dce11216ed48d9a94`, the
authored BIOS
`d42628062ce777e6e7ad2844ce0958e821e728adfdccaab7d7aeb9313b3d59d1` and the
`lag6-witness.ngc` fixture
`065899b19556a4398819b5f6cdd4557a454054609e3fea461c8bb2bcf243bad6`.

### Core options

| Key | Values (first is the default) |
| --- | --- |
| `geosatchel_console_memory` | `enabled`, `disabled` |
| `geosatchel_auto_power` | `enabled`, `disabled` |
| `geosatchel_clock` | `host`, `fixed` (1999-01-01 00:00) |
| `geosatchel_language` | `firmware`, `english`, `japanese` |
| `geosatchel_power_button` | `r3`, `l3`, `r2`, `l2`, `r`, `l`, `select`, `disabled` |

Options take effect when content loads. The language option applies to a
console that has already been set up, and updates the firmware's settings sum
so setup does not run again.

### Console settings

With separately loaded firmware the console keeps its settings across
cartridges, apart from cartridge saves. On quit the core switches the
console off, as an owner would, and writes `geosatchel-console.gsc` to the
save directory. The next launch restores it and switches it on, so the
firmware skips first-time setup. Every cartridge that shares a save directory
shares one console. The file is checksummed, bound to the firmware that wrote
it and replaced atomically; a file that fails those checks is left alone and
the console starts from setup. It is not rewritten if the console cannot
power off, for instance after a guest fault. Deleting it, or disabling
`geosatchel_console_memory`, returns to setup.

The clock is not kept. At every launch the core sets the guest clock to the
host's local time, or to 1999-01-01 00:00 when `geosatchel_clock` is `fixed`.
The saved console's clock is restored first and then replaced, so the guest
always starts at the host's time rather than the time it was switched off.

libfuturo has no host clock. A package load starts the console at
1999-01-01 00:00. A media import restores the saved console,
including its clock, and switches it on, so an imported console keeps the
time it was switched off with.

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
and cartridge mode. Color cartridges and monochrome ones both load; the Color
firmware runs a monochrome cartridge in the video chip's compatibility mode.
Original monochrome hardware is not emulated. It accepts full 4 Mbit and 8 Mbit top-boot images and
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
`left`, `right`, `option`, `power` or `select`. Ranges include both endpoints and can
overlap to hold multiple buttons. Omit the input settings for a run
with no buttons pressed.
The probe fixes the clock, forgets the console and, when
`GS_PROBE_POWER_AT` is set, leaves power-on to the run, so results repeat.
`GS_PROBE_VARIABLES=key=value,...` overrides any core option.
Set `GS_PROBE_CAPTURE_DIRECTORY` to an existing private directory to write
the final frame for each case as an RGB PPM. The probe exits with an error
if it cannot capture a requested frame and refuses to overwrite a capture.
Set `GS_PROBE_CAPTURE_EVERY=N` to also write every Nth frame.
Set `GS_PROBE_AUDIO_FILE` to a new file to keep the run's audio as raw
48 kHz, 16-bit, little-endian stereo.
Keep private media and logs out of the source tree.

## Corpus sweep

`tools/sweep.py` runs every cartridge in a directory through the probe twice,
one process and one empty save directory per run, pressing Power once in both
and A at fixed calls in the scripted run only:

```sh
cmake -S . -B .local/sweep/build -DCMAKE_BUILD_TYPE=Release -DGS_BUILD_LIBRETRO=ON
cmake --build .local/sweep/build --parallel
python3 -I tools/sweep.py --build .local/sweep/build \
    --system .local/sweep/system --carts .local/sweep/carts --out .local/sweep/results
```

`results.tsv` reports several things separately. `progress` says what the
picture did; `result` says whether 4200 calls finished without a load refusal
or guest fault. `audio-rms` and `audio-peak` are the integer root-mean-square
and peak of the run's raw capture, and `audio-rung` buckets them: `silent` when
the peak is 0, `quiet` when the RMS is below 256, `audible` when the RMS is at
least 256, and `hot` when the peak is above 29491. A case with no capture
reports `audio-rung` `missing` and fails, and each case captures into a fresh
`input/` directory so a reused case cannot read a stale capture.

The input and control rungs come from the pair of runs. The control run omits
the scripted input but keeps `GS_PROBE_POWER_AT`, so the console still boots
with no buttons pressed. Ambient `GS_PROBE_INPUT` and `GS_PROBE_OPTION_RANGE`
are cleared from both runs; `GS_PROBE_VARIABLES` (core-option overrides)
applies to both, so the pair differs only in the scripted input. `control-changes` counts adjacent control checkpoints
that differ, and `control-rung` is `quiet` when that count is zero and
`active` otherwise. A control process that exits non-zero or writes no
checkpoints is a case failure: `result` reports `control harness failure,
exit N` (or `no frames`) and `control-rung` is `failed`, so a control that
never ran cannot pass as a quiet one. `input-changes` counts checkpoints
present in both runs
where the scripted frame differs from the control frame, and `input-rung` is
`responded` when that count is positive, `no response` when it is zero and the
control is quiet, and `unattributed` when the control moved. Comparing the
pair is what makes a one-time reaction before the first checkpoint visible;
the control's own changes never stand in for the input response.
`--require-quiet-control` makes the sweep exit 1 and print
`sweep: control active for <cartridge>` for each case whose control changed
within the run, and `sweep: control failed for <cartridge>` for each case
whose control process failed; without the flag an active control is reported
but not fatal.

`--expect-cases N` fails unless exactly N cartridges match. A directory with no
matching cartridge exits 2 with `sweep: no cases ran`, and a different count
exits 2 with `sweep: expected N cases, ran M`, so an accidentally empty corpus
is an error instead of a silent pass.

`--plant NAME` proves the classifier itself fails on a known-active control.
The authored `control-active.ngc` fixture cycles its backdrop palette every
vblank with no input. The sweep requires a matched cartridge whose stem is
NAME; otherwise it exits 2 with `sweep: plant NAME missing`. If that case's
control is active it prints `sweep: plant NAME control active` and exits 1; if
the control stayed quiet it prints `sweep: plant NAME stayed quiet` and exits
3, so both outcomes are distinguishable. The plant check applies independently
of `--require-quiet-control`.

`--calls` sets the run length (default 4200, 1 through 36000) and
`--capture-every` sets the checkpoint interval (default 525). `--calls` must be
above the one-call Power press and a multiple of `--capture-every`.

A cartridge can complete and still sit on a blank screen, so read the
`sheet-N.png` contact sheets, which show one row per cartridge in table order.
None of this shows that a game is playable. Keep the cartridges, firmware and
results under `.local/` or outside the checkout.
