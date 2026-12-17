#include <libretro.h>
#include "read-cart.h"

#include <stdarg.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

enum { WIDTH = 160, HEIGHT = 152, CART_SIZE = 512 * 1024 };
static unsigned inputs, video_calls, audio_calls, polls, reads, format_calls;
static size_t audio_frames;
static bool allow_format = true, audible;
static uint32_t overlap;
static const char *system_directory;
static unsigned null_video, frame_errors;
static char first_error[256];

static void log_message(enum retro_log_level level, const char *format, ...)
{
    if (level != RETRO_LOG_ERROR || !strstr(format, "frame failed"))
        return;
    ++frame_errors;
    if (frame_errors == 1) {
        va_list args;
        va_start(args, format);
        vsnprintf(first_error, sizeof(first_error), format, args);
        va_end(args);
    }
}

static bool frontend(unsigned command, void *data)
{
    if (command == RETRO_ENVIRONMENT_GET_LOG_INTERFACE) {
        ((struct retro_log_callback *)data)->log = log_message;
        return true;
    }
    if (command == RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY) {
        *(const char **)data = system_directory;
        return system_directory != NULL;
    }
    if (command == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT) {
        CHECK(*(enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888);
        ++format_calls;
        return allow_format;
    }
    if (command == RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS) {
        const struct retro_input_descriptor *input = data;
        unsigned descriptors = 0, described = 0;
        while (input->description) {
            CHECK(input->port == 0 && input->device == RETRO_DEVICE_JOYPAD);
            CHECK(input->index == 0 && input->id < 16);
            CHECK(!(described & (1u << input->id)));
            described |= 1u << input->id;
            ++descriptors;
            ++input;
            CHECK(descriptors <= 8);
            if (input->id == RETRO_DEVICE_ID_JOYPAD_R3)
                CHECK(!strcmp(input->description, "Power"));
            if (input->id == RETRO_DEVICE_ID_JOYPAD_START)
                CHECK(!strcmp(input->description, "Option"));
        }
        CHECK(descriptors == 8 && (described & (1u << RETRO_DEVICE_ID_JOYPAD_R3)));
        CHECK(!(described & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT)));
        return true;
    }
    return false;
}

static void draw(const void *data, unsigned width, unsigned height, size_t pitch)
{
    CHECK(width == WIDTH && height == HEIGHT && pitch == WIDTH * sizeof(uint32_t));
    if (!data) {
        ++null_video;
        ++video_calls;
        return;
    }
    const uint32_t *pixels = data;
    overlap = pixels[32 * WIDTH + 32];
    CHECK(pixels[32 * WIDTH + 48] == UINT32_C(0x0000ff));
    ++video_calls;
}

static void sample(int16_t left, int16_t right)
{
    audible |= left != 0 || right != 0;
    ++audio_frames;
}

static size_t batch(const int16_t *data, size_t frames)
{
    CHECK(data && (frames == 611 || frames == 800 || frames == 801));
    for (size_t i = 0; i < frames; ++i)
        sample(data[i * 2], data[i * 2 + 1]);
    ++audio_calls;
    return frames;
}

static void poll(void)
{
    ++polls;
}

static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    CHECK(polls > video_calls && device == RETRO_DEVICE_JOYPAD && index == 0 && port == 0);
    CHECK(id < 16);
    reads |= 1u << id;
    return (inputs & (1u << id)) != 0;
}

static void frame(uint32_t expected_color, size_t expected_audio)
{
    unsigned old_video_calls = video_calls;
    size_t old_audio_frames = audio_frames;
    unsigned old_polls = polls;
    retro_run();
    CHECK(video_calls == old_video_calls + 1 && polls == old_polls + 1);
    CHECK(overlap == expected_color && audio_frames == old_audio_frames + expected_audio);
}

/* Returns a bit per call, call 1 first, for calls where the guest saw the
   button its cartridge watches, with that pad button held for press_frames. */
static uint64_t seen_calls(const struct retro_game_info *game, unsigned id,
                           unsigned press_frames, unsigned select_from)
{
    CHECK(retro_load_game(game));
    uint64_t seen = 0;
    for (unsigned i = 1; i <= 40; ++i) {
        inputs = i <= press_frames ? 1u << id : 0;
        if (select_from && i >= select_from && i <= press_frames)
            inputs |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
        retro_run();
        seen |= (uint64_t)(overlap == 0x00ff00) << (i - 1);
    }
    retro_unload_game();
    return seen;
}

int main(int argc, char **argv)
{
    CHECK(argc == 4);
    size_t size = 0;
    unsigned char *cart = read_cart(argv[1], CART_SIZE + 1, &size);
    CHECK(cart && size == CART_SIZE);
    CHECK(retro_api_version() == 1);
    retro_set_environment(frontend);
    retro_set_video_refresh(draw);
    retro_set_audio_sample(sample);
    retro_set_audio_sample_batch(batch);
    retro_set_input_poll(poll);
    retro_set_input_state(input);
    retro_init();

    struct retro_system_info system;
    retro_get_system_info(&system);
    CHECK(strcmp(system.library_name, "geosatchel") == 0 && !system.need_fullpath);
    struct retro_system_av_info av;
    retro_get_system_av_info(&av);
    CHECK(av.geometry.base_width == WIDTH && av.geometry.base_height == HEIGHT);
    CHECK(av.timing.fps == 6144000.0 / 102485 && av.timing.sample_rate == 48000.0);
    struct retro_game_info game = {.data = cart, .size = size};
    struct retro_game_info short_game = {.data = cart, .size = size - 1};
    CHECK(!retro_load_game(&short_game) && !format_calls);
    CHECK(retro_load_game(&game) && format_calls == 1);
    /* The first call after a load ends before the first vblank, so it is the
       short one: 611 samples. A button held from the start is then read at
       the vblank that opens the next call and shows in it. */
    frame(0xff0000, 611);
    CHECK(audio_calls == 1); /* nothing sounds before the first vblank */
    CHECK(!retro_load_game(&short_game) && format_calls == 1);
    allow_format = false;
    CHECK(!retro_load_game(&game) && format_calls == 2);
    allow_format = true;
    inputs = 1u << RETRO_DEVICE_ID_JOYPAD_A;
    frame(0x00ff00, 801);
    CHECK(audible);
    frame(0x00ff00, 800);
    retro_reset();
    frame(0xff0000, 611);
    retro_unload_game();
    unsigned previous_frame = video_calls;
    retro_run();
    CHECK(video_calls == previous_frame);

    /* Vary the authored IRQ’s AND immediate to observe each target guest bit. */
    static const unsigned ids[] = {
        RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN,
        RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
        RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B
    };
    static const unsigned char irq_head[] = {0xc1, 0xb0, 0, 0x21, 0xc9, 0xcc, 0x10};
    CHECK(memcmp(cart + 0x200, irq_head, sizeof(irq_head)) == 0);
    for (unsigned bit = 0; bit < sizeof(ids) / sizeof(ids[0]); ++bit) {
        cart[0x206] = (unsigned char)(1u << bit);
        inputs = 1u << ids[bit];
        if (bit == 0 || bit == 3)
            inputs = (1u << RETRO_DEVICE_ID_JOYPAD_UP) | (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT);
        CHECK(retro_load_game(&game));
        reads = 0;
        frame(0xff0000, 611);
        frame(0x00ff00, 801);
        CHECK(reads & (1u << ids[bit]));
        retro_unload_game();
    }
    /* Start is guest Option and arrives on the same call as any other button.
       Start with Select is the frontend's quit chord, which the guest does not
       see while both are held. */
    static const unsigned lengths[] = {1, 2, 3, 6, 12, 30};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
        cart[0x206] = 0x10;
        uint64_t a = seen_calls(&game, RETRO_DEVICE_ID_JOYPAD_A, lengths[i], 0);
        cart[0x206] = 0x40;
        CHECK(seen_calls(&game, RETRO_DEVICE_ID_JOYPAD_START, lengths[i], 0) == a);
        CHECK(lengths[i] < 2 || a != 0);
    }
    CHECK(seen_calls(&game, RETRO_DEVICE_ID_JOYPAD_START, 30, 1) == 0);
    /* Run-ahead saves, runs on and restores; the replayed frame is identical. */
    cart[0x206] = 0x10;
    CHECK(retro_serialize_size() == 0 && retro_load_game(&game));
    size_t state_bytes = retro_serialize_size();
    void *state = malloc(state_bytes), *later = malloc(state_bytes), *again = malloc(state_bytes);
    CHECK(state && later && again && retro_serialize(state, state_bytes));
    inputs = 1u << RETRO_DEVICE_ID_JOYPAD_A;
    retro_run();
    CHECK(retro_serialize(later, state_bytes) && retro_unserialize(state, state_bytes));
    retro_run();
    CHECK(retro_serialize(again, state_bytes) && memcmp(later, again, state_bytes) == 0);
    retro_unload_game();
    free(state);
    free(later);
    free(again);
    cart[0x206] = 0x40;
    /* Menu first, then View: Option is visible only until View joins. */
    CHECK(seen_calls(&game, RETRO_DEVICE_ID_JOYPAD_START, 30, 4) == 6);
    cart[0x206] = 0x10;
    inputs = 1u << RETRO_DEVICE_ID_JOYPAD_A;
    CHECK(retro_load_game(&game));
    retro_set_controller_port_device(0, RETRO_DEVICE_NONE);
    retro_set_controller_port_device(1, RETRO_DEVICE_JOYPAD);
    retro_set_audio_sample_batch(NULL);
    unsigned batches = audio_calls;
    reads = 0;
    frame(0xff0000, 611);
    frame(0xff0000, 801);
    CHECK(reads == 0 && audio_calls == batches);

    size_t boot_size = 0;
    unsigned char *boot = read_cart(argv[2], CART_SIZE + 1, &boot_size);
    CHECK(boot && boot_size == CART_SIZE);
    struct retro_game_info boot_game = {.data = boot, .size = boot_size};
    CHECK(!retro_load_game(&boot_game));
    frame(0xff0000, 800);
    system_directory = argv[3];
    CHECK(retro_load_game(&boot_game));
    retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
    frame(0xff0000, 611);
    frame(0x00ff00, 801);
    system_directory = NULL;
    CHECK(!retro_load_game(&boot_game));
    frame(0x00ff00, 800);
    CHECK(frame_errors == 0);

    /* An admitted cartridge with an unsupported first instruction reproduces
       the silent null-frame path without using a retail image. */
    CHECK(cart[0x40] == 0x47);
    cart[0x40] = 0x01;
    CHECK(retro_load_game(&game));
    size_t before_audio = audio_frames;
    for (unsigned i = 0; i < 180; ++i)
        retro_run();
    CHECK(null_video == 180 && audio_frames == before_audio);
    CHECK(frame_errors == 1);
    CHECK(strstr(first_error, "status=7 frame=1 tick=6 cpu=TLCS-900/H pc=0x200040 opcode=0x01"));
    retro_reset();
    retro_run();
    CHECK(frame_errors == 2 && null_video == 181);
    CHECK(retro_load_game(&game));
    retro_run();
    CHECK(frame_errors == 3 && null_video == 182);

    /* Every Z80 opcode has a meaning: an unassigned ED in the sound
       bootstrap is a no-op. */
    cart[0x40] = 0x47;
    CHECK(cart[0x49] == 0x31);
    cart[0x49] = 0xed;
    frame_errors = 0;
    CHECK(retro_load_game(&game));
    retro_run();
    CHECK(frame_errors == 0 && null_video == 182);
    retro_deinit();
    free(boot);
    free(cart);
    puts("libretro: shared ABI, RGB and stereo cadence, inputs and lifecycle passed");
    return 0;
}
