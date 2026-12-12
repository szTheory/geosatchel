#include <libretro.h>
#include "read-cart.h"

#include <errno.h>
#include <stdarg.h>
#include <string.h>

enum { DEFAULT_CALLS = 180, MAX_CALLS = 3600, CART_LIMIT = 512 * 1024 };
static const char *system_directory, *save_directory, *capture_directory;
static unsigned null_video, nonblank_video, audio_callbacks, nonzero_audio;
static unsigned case_number, frame_number, run_calls;
static bool captured;

static void log_message(enum retro_log_level level, const char *format, ...)
{
    if (level < RETRO_LOG_WARN)
        return;
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
}

static bool environment(unsigned command, void *data)
{
    switch (command) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)data = system_directory;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)data = save_directory;
        return save_directory && save_directory[0];
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        return *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = log_message;
        return true;
    default:
        return false;
    }
}

static bool capture(const uint8_t *frame, unsigned width, unsigned height, size_t pitch)
{
    char path[4096];
    int len = snprintf(path, sizeof(path), "%s/case-%u-frame-%u.ppm",
                       capture_directory, case_number, frame_number);
    if (len < 0 || (size_t)len >= sizeof(path))
        return false;
    FILE *out = fopen(path, "wbx");
    if (!out)
        return false;
    bool ok = fprintf(out, "P6\n%u %u\n255\n", width, height) > 0;
    for (unsigned y = 0; ok && y < height; ++y) {
        for (unsigned x = 0; ok && x < width; ++x) {
            uint32_t color;
            memcpy(&color, frame + (size_t)y * pitch + x * sizeof(color), sizeof(color));
            const uint8_t rgb[] = {(uint8_t)(color >> 16), (uint8_t)(color >> 8), (uint8_t)color};
            ok = fwrite(rgb, 1, sizeof(rgb), out) == sizeof(rgb);
        }
    }
    if (fclose(out) || !ok) {
        remove(path);
        return false;
    }
    return true;
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
    if (!data) {
        ++null_video;
        return;
    }
    const uint8_t *frame = data;
    if (capture_directory && frame_number == run_calls)
        captured = capture(frame, width, height, pitch);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            uint32_t color;
            memcpy(&color, frame + (size_t)y * pitch + x * sizeof(color), sizeof(color));
            if (color & UINT32_C(0x00ffffff)) {
                ++nonblank_video;
                return;
            }
        }
    }
}

static size_t audio(const int16_t *data, size_t frames)
{
    ++audio_callbacks;
    for (size_t i = 0; i < frames * 2; ++i) {
        if (data[i] != 0) {
            ++nonzero_audio;
            break;
        }
    }
    return frames;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fputs("Usage: gs-libretro-probe SYSTEM-DIRECTORY CART [CART ...]\n", stderr);
        return 2;
    }
    system_directory = argv[1];
    save_directory = getenv("GS_PROBE_SAVE_DIRECTORY");
    capture_directory = getenv("GS_PROBE_CAPTURE_DIRECTORY");
    if (capture_directory && !capture_directory[0]) {
        fputs("GS_PROBE_CAPTURE_DIRECTORY must name an existing directory.\n", stderr);
        return 2;
    }
    run_calls = DEFAULT_CALLS;
    const char *calls = getenv("GS_PROBE_CALLS");
    if (calls) {
        char *end;
        errno = 0;
        unsigned long count = strtoul(calls, &end, 10);
        if (errno || end == calls || *end || !count || count > MAX_CALLS) {
            fputs("GS_PROBE_CALLS must be between 1 and 3600.\n", stderr);
            return 2;
        }
        run_calls = (unsigned)count;
    }
    retro_set_environment(environment);
    retro_set_video_refresh(video);
    retro_set_audio_sample_batch(audio);
    retro_init();
    int result = 0;
    for (int i = 2; i < argc; ++i) {
        size_t size = 0;
        unsigned char *cart = read_cart(argv[i], CART_LIMIT + 1, &size);
        case_number = (unsigned)(i - 1);
        printf("case=%u\n", case_number);
        if (!cart) {
            puts("cartridge could not be read");
            result = 1;
            continue;
        }
        struct retro_game_info game = {.data = cart, .size = size};
        bool loaded = retro_load_game(&game);
        free(cart);
        if (!loaded) {
            puts("load refused");
            result = 1;
            continue;
        }
        null_video = nonblank_video = audio_callbacks = nonzero_audio = 0;
        captured = false;
        for (frame_number = 1; frame_number <= run_calls; ++frame_number)
            retro_run();
        printf("calls=%u null_video=%u nonblank_video=%u audio_callbacks=%u nonzero_audio_callbacks=%u\n",
               run_calls, null_video, nonblank_video, audio_callbacks, nonzero_audio);
        if (capture_directory && !captured) {
            puts("final frame could not be captured");
            result = 1;
        }
        retro_unload_game();
    }
    retro_deinit();
    return result;
}
