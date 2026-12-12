#include <libretro.h>
#include "read-cart.h"

#include <stdarg.h>
#include <string.h>

enum { RUN_CALLS = 180, CART_LIMIT = 512 * 1024 };
static const char *system_directory, *save_directory;
static unsigned null_video, nonblank_video, audio_callbacks, nonzero_audio;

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

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
    if (!data) {
        ++null_video;
        return;
    }
    const uint8_t *frame = data;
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
    retro_set_environment(environment);
    retro_set_video_refresh(video);
    retro_set_audio_sample_batch(audio);
    retro_init();
    int result = 0;
    for (int i = 2; i < argc; ++i) {
        size_t size = 0;
        unsigned char *cart = read_cart(argv[i], CART_LIMIT + 1, &size);
        printf("case=%d\n", i - 1);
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
        for (unsigned call = 0; call < RUN_CALLS; ++call)
            retro_run();
        printf("calls=%u null_video=%u nonblank_video=%u audio_callbacks=%u nonzero_audio_callbacks=%u\n",
               RUN_CALLS, null_video, nonblank_video, audio_callbacks, nonzero_audio);
        retro_unload_game();
    }
    retro_deinit();
    return result;
}
