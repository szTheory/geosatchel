#ifndef GEOSATCHEL_H
#define GEOSATCHEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The boot firmware filename the libretro host looks for in the system
   directory. Kept here so the core and its .info parity tests cannot drift. */
#define GS_FIRMWARE_NAME "geosatchel-boot.bios"

enum {
    GS_WIDTH = 160,
    GS_HEIGHT = 152,
    GS_CLOCK = 6144000,
    GS_FRAME_TICKS = 102485,
    GS_AUDIO_RATE = 48000,
    GS_MAX_AUDIO_FRAMES = 801,
    GS_CART_BYTES = 512 * 1024,
    GS_CART_8MBIT_BYTES = 1024 * 1024,
    GS_CART_16MBIT_BYTES = 2 * 1024 * 1024,
    GS_CART_32MBIT_BYTES = 4 * 1024 * 1024, /* two 16 Mbit chips */
    GS_CART_MAX_BYTES = GS_CART_32MBIT_BYTES,
    GS_FIRMWARE_BYTES = 64 * 1024,
    GS_CONSOLE_VERSION = 1,
    GS_CONSOLE_BYTES = 16739, /* a saved powered-off console, version 1 */
    GS_POWER_OFF_FRAMES = 600
};

enum gs_button {
    GS_UP = 1, GS_DOWN = 2, GS_LEFT = 4, GS_RIGHT = 8,
    GS_A = 16, GS_B = 32, GS_OPTION = 64, GS_POWER = 128, GS_BUTTONS = 255
};

typedef enum {
    GS_OK, GS_INVALID_ARGUMENT, GS_TRUNCATED_CART, GS_UNSUPPORTED_GEOMETRY,
    GS_WRONG_PROFILE, GS_MALFORMED_CART, GS_NO_CART, GS_GUEST_FAULT,
    GS_NO_FIRMWARE, GS_MALFORMED_FIRMWARE, GS_STILL_POWERED, GS_BAD_CONSOLE_STATE
} gs_status;

typedef enum { GS_LANGUAGE_JAPANESE, GS_LANGUAGE_ENGLISH } gs_language;

typedef struct {
    uint16_t year; /* 1990 to 2089 */
    uint8_t month, day, hour, minute, second;
} gs_clock;

typedef struct gs_machine gs_machine;

typedef enum {
    GS_CPU_NONE, GS_CPU_TLCS900H, GS_CPU_Z80
} gs_cpu;

typedef struct {
    gs_cpu cpu;
    uint32_t pc;
    uint8_t opcode;
} gs_guest_fault;

typedef struct {
    const uint8_t *rgb24;
    const int16_t *stereo;
    size_t audio_frames;
    uint64_t ticks;
} gs_frame;

gs_machine *gs_create(void);
void gs_destroy(gs_machine *machine);
/* Copies the diagnostic image. A failure preserves the previous session. */
gs_status gs_load_diagnostic(gs_machine *machine, const void *cart, size_t bytes);
/* Copies separately supplied firmware and a full 4, 8, 16 or 32 Mbit raw
   Color cartridge image. A failed load preserves the previous session. */
gs_status gs_load_color(gs_machine *machine, const void *firmware, size_t firmware_bytes,
                        const void *cart, size_t cart_bytes);
/* Copies the authored Original Pocket firmware and 4 Mbit diagnostic cartridge.
   A failed load preserves the previous session. */
gs_status gs_load_original_diagnostic(gs_machine *machine, const void *firmware,
                                      size_t firmware_bytes, const void *cart, size_t cart_bytes);
gs_status gs_reset(gs_machine *machine);
/* Resets the machine but keeps the battery-backed RAM and clock, as the
   console's reset button does. A reset never discards play-time progress. */
gs_status gs_reset_preserving_memory(gs_machine *machine);
/* Flash is machine-owned. A restored image becomes the clean baseline. */
const uint8_t *gs_flash_image(const gs_machine *machine, size_t *bytes);
gs_status gs_flash_restore(gs_machine *machine, const void *image, size_t bytes);
bool gs_flash_changed(const gs_machine *machine);
void gs_flash_mark_saved(gs_machine *machine);
/* Differs after any change to flash, so a host can wait for writes to settle. */
uint32_t gs_flash_revision(const gs_machine *machine);
/* The guest's battery-backed work RAM, borrowed until the machine is destroyed.
   The libretro adapter exposes it as system RAM so a host can inspect or patch
   the running console. */
uint8_t *gs_machine_ram(gs_machine *machine, size_t *bytes);
/* The console's battery-backed state is separate from cartridge flash. After a
   load, restore a saved console and ask for power; the firmware then starts the
   cartridge without its first-time setup. To save one, power off and serialize
   GS_CONSOLE_BYTES. A rejected restore leaves the session untouched. */
void gs_power_on(gs_machine *machine);
gs_status gs_power_off(gs_machine *machine);
bool gs_is_powered_off(const gs_machine *machine);
gs_status gs_console_save(const gs_machine *machine, void *state, size_t bytes);
gs_status gs_console_restore(gs_machine *machine, const void *state, size_t bytes);
/* The clock advances with emulated time from whatever the host sets. */
gs_status gs_set_clock(gs_machine *machine, const gs_clock *clock);
gs_status gs_set_language(gs_machine *machine, gs_language language);
/* A save state holds the whole machine, cartridge flash included, and loads
   only into the same build with the same firmware and cartridge. A rejected
   load changes nothing. A load that moves flash leaves it marked changed. */
size_t gs_state_bytes(const gs_machine *machine);
gs_status gs_state_save(const gs_machine *machine, void *state, size_t bytes);
gs_status gs_state_load(gs_machine *machine, const void *state, size_t bytes);
/* Runs at most one frame. Output spans are borrowed until the next operation.
   On GS_GUEST_FAULT, ticks is the stop position and output spans are empty. */
gs_status gs_run_frame(gs_machine *machine, uint32_t buttons, gs_frame *frame);
/* Returns the first CPU fault in the current session, if available. The
   program counter is in that CPU's address space. Reset clears the fault. */
bool gs_get_guest_fault(const gs_machine *machine, gs_guest_fault *fault);
/* The build's MAJOR.MINOR.PATCH version, derived from version.txt. */
const char *gs_version(void);

#endif
