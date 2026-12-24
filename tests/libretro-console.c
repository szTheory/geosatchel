/* Drives the real libretro adapter through one fresh process per console-file
   case. Each process loads once and unloads once, so `keep_console` runs on
   exactly the state the driver set up. */
#include <libretro.h>
#include "geosatchel.h"
#include "read-cart.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(2); \
} } while (0)

/* One backdrop palette entry is 0x11 per witness number: 1 -> 0x110000. */
enum { WITNESS_STEP = 0x110000 };
/* Work RAM is guest 0x4000..0x7fff; the witness byte lives at guest 0x6f10. */
enum { WITNESS_RAM = 0x6f10 - 0x4000 };
static const char *system_directory, *save_directory;
static unsigned held;
static uint32_t first_pixel = UINT32_MAX;
static bool faulted;
static uint32_t expected_pixel = 0xaa5500u;
static unsigned expected_witness = UINT_MAX, last_witness = UINT_MAX;
static bool reported_pixel, reported_witness;
/* "saved console refused; starting from setup", "console did not power off;
   keeping the previous settings" and "console settings write failed". */
static unsigned markers[3];

/* Records the first mismatched value so a failure names what the reset should
   have produced, not whatever the last check happened to want. */
static int check_pixel(uint32_t want)
{
    if (first_pixel == want)
        return 0;
    if (!reported_pixel) {
        reported_pixel = true;
        expected_pixel = want;
    }
    return 1;
}

static const uint8_t *system_ram(void)
{
    return retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM)
               ? retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM)
               : NULL;
}

/* A real reset re-runs the cartridge entry. Because the setup marker survived
   in RAM, the entry takes its skip branch and rewrites the witness byte to 1.
   A no-op reset leaves it at 2, and a reset that dropped RAM re-runs setup and
   also leaves 2, so only a reset that ran and kept the memory shows 1. */
static int check_witness(unsigned want)
{
    const uint8_t *ram = system_ram();
    last_witness = ram ? ram[WITNESS_RAM] : UINT_MAX;
    if (last_witness == want)
        return 0;
    if (!reported_witness) {
        reported_witness = true;
        expected_witness = want;
    }
    return 1;
}

static void log_message(enum retro_log_level level, const char *format, ...)
{
    (void)level;
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    fputs(line, stderr);
    if (strstr(line, "saved console refused; starting from setup"))
        ++markers[0];
    else if (strstr(line, "console did not power off; keeping the previous settings"))
        ++markers[1];
    else if (strstr(line, "console settings write failed"))
        ++markers[2];
}

/* A saved console is the only case where the adapter should request the
   power-on NMI. Requesting it on a fresh boot leaves it pending, and a cart
   that busy-spins never consumes it, so the power-off NMI would resume the
   console instead of keeping it off. */
static bool saved_console_present(void)
{
    static const char name[] = "/geosatchel-console.gsc";
    size_t length = strlen(save_directory);
    char *path = malloc(length + sizeof(name));
    if (!path)
        return false;
    memcpy(path, save_directory, length);
    memcpy(path + length, name, sizeof(name));
    FILE *file = fopen(path, "rb");
    bool present = file != NULL;
    if (file)
        fclose(file);
    free(path);
    return present;
}

static bool environment(unsigned cmd, void *value)
{
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)value = system_directory;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)value = save_directory;
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)value)->log = log_message;
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *variable = value;
        if (strcmp(variable->key, "geosatchel_clock") == 0) {
            variable->value = "fixed";
            return true;
        }
        if (strcmp(variable->key, "geosatchel_auto_power") == 0) {
            /* A saved console is the only case where the adapter should
               request the power-on NMI. A foreign or damaged file exists but
               is refused, so the driver disables the request for those runs;
               otherwise the pending request would undo the power-off. */
            const char *forced = getenv("GEOSATCHEL_AUTO_POWER");
            if (forced && *forced)
                variable->value = strcmp(forced, "disabled") == 0 ? "disabled" : "enabled";
            else
                variable->value = saved_console_present() ? "enabled" : "disabled";
            return true;
        }
        return false;
    }
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        return *(const enum retro_pixel_format *)value == RETRO_PIXEL_FORMAT_XRGB8888;
    default:
        return false;
    }
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
    if (!data) {
        faulted = true;
        return;
    }
    if (width == GS_WIDTH && height == GS_HEIGHT && pitch >= sizeof(first_pixel))
        memcpy(&first_pixel, data, sizeof(first_pixel));
}

static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    return port == 0 && device == RETRO_DEVICE_JOYPAD && index == 0 &&
           id < 32 && (held & (1u << id)) != 0;
}

static void frames(unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        retro_run();
}

int main(int argc, char **argv)
{
    if (argc < 5 || argc > 6)
        return 2;
    system_directory = argv[1];
    save_directory = argv[2];
    const char *mode = argv[4];
    size_t size = 0;
    unsigned char *cart = read_cart(argv[3], GS_CART_MAX_BYTES + 1, &size);
    CHECK(cart && size >= GS_CART_BYTES);
    unsigned expected = 0;
    if (strcmp(mode, "witness") == 0) {
        CHECK(argc == 6);
        expected = (unsigned)strtoul(argv[5], NULL, 0);
    } else {
        CHECK(strcmp(mode, "play-a") == 0 || strcmp(mode, "power-off-fail") == 0 ||
              strcmp(mode, "fault") == 0 || strcmp(mode, "reset-fresh") == 0 ||
              strcmp(mode, "reset-resumed") == 0);
        if (strcmp(mode, "fault") == 0) {
            /* The guest starts at the cartridge's own entry vector. */
            uint32_t entry = cart[0x1c] | (uint32_t)cart[0x1d] << 8 |
                             (uint32_t)cart[0x1e] << 16 | (uint32_t)cart[0x1f] << 24;
            uint32_t offset = entry - 0x200000u;
            CHECK(offset < size);
            cart[offset] = 0x01; /* an unsupported opcode, so the guest faults */
        }
    }

    retro_set_environment(environment);
    retro_set_video_refresh(video);
    retro_set_input_state(input);
    retro_init();
    struct retro_game_info game = {.data = cart, .size = size};
    bool loaded = retro_load_game(&game);
    free(cart);
    CHECK(loaded);

    int result = 0;
    if (strcmp(mode, "witness") == 0) {
        frames(3);
        uint32_t want = (uint32_t)expected * WITNESS_STEP;
        if (first_pixel != want)
            result = 1;
    } else if (strcmp(mode, "play-a") == 0) {
        frames(3);
        held = 1u << RETRO_DEVICE_ID_JOYPAD_A;
        frames(2);
        held = 0;
        frames(1);
        if (first_pixel != 0xaa5500u)
            result = 1;
    } else if (strcmp(mode, "power-off-fail") == 0) {
        frames(3);
    } else if (strcmp(mode, "reset-fresh") == 0) {
        /* Setup writes witness 2 and leaves the sentinel at zero. A reset
           re-runs the entry; the marker survived in RAM, so the skip branch
           writes witness 1 and colors the backdrop 0x110000. A no-op reset
           leaves witness 2 and 0x220000, and a reset that dropped RAM re-runs
           setup and also leaves 0x220000. Only a reset that ran and kept the
           memory shows witness 1. */
        frames(3);
        result |= check_pixel(0x220000u);
        retro_reset();
        frames(2);
        result |= check_pixel(0x110000u);
        result |= check_witness(1);
        /* A play-time sentinel written after the reset also survives to the
           next frame and stays displayed. */
        held = 1u << RETRO_DEVICE_ID_JOYPAD_A;
        frames(2);
        held = 0;
        frames(1);
        result |= check_pixel(0xaa5500u);
    } else if (strcmp(mode, "reset-resumed") == 0) {
        /* A restored session writes a new value after launch. The reset must
           keep that value and re-run the entry from the restored RAM, not
           revert to the launch-time console. The pixel proves the value
           survived; the witness proves the entry re-ran. */
        frames(2);
        held = 1u << RETRO_DEVICE_ID_JOYPAD_B;
        frames(2);
        held = 0;
        frames(1);
        result |= check_pixel(0xbb5500u);
        retro_reset();
        frames(2);
        result |= check_pixel(0xbb5500u);
        result |= check_witness(1);
    }
    /* "fault" unloads without running a frame; both failure modes exit 0 and
       let the driver inspect the log and the file. */
    /* Exactly one unload, so the console is stored or refused once. */
    retro_deinit();

    printf("console-harness: %s witness=%u pixel=%06x\n", mode,
           (unsigned)(first_pixel / WITNESS_STEP), (unsigned)first_pixel);
    fprintf(stderr, "console-harness: %s faulted=%d markers=%u/%u/%u\n", mode,
            (int)faulted, markers[0], markers[1], markers[2]);
    if (result && strcmp(mode, "witness") == 0)
        fprintf(stderr, "witness=%u expected=%u\n",
                (unsigned)(first_pixel / WITNESS_STEP), expected);
    else if (result) {
        fprintf(stderr, "pixel=%06x expected=%06x\n", (unsigned)first_pixel,
                (unsigned)expected_pixel);
        if (expected_witness != UINT_MAX)
            fprintf(stderr, "witness=%u expected-witness=%u\n", last_witness,
                    expected_witness);
    }
    return result;
}
