#include <libretro.h>
#include "read-cart.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

enum { CART_SIZE = 512 * 1024, BATCH_SHORT, BATCH_OVER };

static unsigned short_returns, audio_calls;
static unsigned batch_mode = BATCH_SHORT;
static size_t offered;
static bool sample_fallback;
static char record[256];

static void log_message(enum retro_log_level level, const char *format, ...)
{
    if (level < RETRO_LOG_WARN || !strstr(format, "short return"))
        return;
    ++short_returns;
    if (short_returns == 1) {
        va_list args;
        va_start(args, format);
        vsnprintf(record, sizeof(record), format, args);
        va_end(args);
    }
}

static bool frontend(unsigned command, void *data)
{
    if (command == RETRO_ENVIRONMENT_GET_LOG_INTERFACE) {
        ((struct retro_log_callback *)data)->log = log_message;
        return true;
    }
    if (command == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT)
        return true;
    return false;
}

static void sample(int16_t left, int16_t right)
{
    (void)left;
    (void)right;
    sample_fallback = true;
}

static size_t short_batch(const int16_t *data, size_t frames)
{
    CHECK(data);
    offered = frames;
    ++audio_calls;
    return batch_mode == BATCH_OVER ? frames + 100 : frames / 2;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    size_t size = 0;
    unsigned char *cart = read_cart(argv[1], CART_SIZE + 1, &size);
    CHECK(cart && size == CART_SIZE);
    retro_set_environment(frontend);
    retro_set_video_refresh(NULL);
    retro_set_audio_sample(sample);
    retro_set_audio_sample_batch(short_batch);
    retro_set_input_poll(NULL);
    retro_set_input_state(NULL);
    retro_init();
    struct retro_game_info game = {.data = cart, .size = size};
    CHECK(retro_load_game(&game));
    retro_run();
    CHECK(offered == 611);
    CHECK(short_returns == 1);
    CHECK(!sample_fallback);
    CHECK(audio_calls == 1);
    CHECK(strstr(record, "offered=611 consumed=305"));

    /* A second short frame in the same load adds no record. */
    unsigned before = audio_calls;
    retro_run();
    CHECK(audio_calls == before + 1);
    CHECK(short_returns == 1);
    CHECK(!sample_fallback);

    /* An over-return is full consumption: no record, no underflow. */
    retro_unload_game();
    batch_mode = BATCH_OVER;
    CHECK(retro_load_game(&game));
    before = audio_calls;
    retro_run();
    CHECK(audio_calls == before + 1);
    CHECK(short_returns == 1);
    CHECK(!sample_fallback);

    /* A reload resets the one-shot flag, so the next load records once. */
    retro_unload_game();
    batch_mode = BATCH_SHORT;
    CHECK(retro_load_game(&game));
    before = audio_calls;
    retro_run();
    CHECK(audio_calls == before + 1);
    CHECK(short_returns == 2);
    CHECK(!sample_fallback);

    retro_unload_game();
    retro_deinit();
    free(cart);
    puts("libretro-audio: short batch return recorded and remainder dropped.");
    return 0;
}
