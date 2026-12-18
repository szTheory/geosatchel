/* Run-ahead equivalence and safe-value boundary, using authored fixtures.
   Models RetroArch's single-instance run-ahead: poll once, run the real
   frame, save, run N speculative frames with the cached input, display the
   last, and restore. */
#include <libretro.h>
#include "read-cart.h"

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

enum { WIDTH = 160, HEIGHT = 152, CART_SIZE = 512 * 1024, FRAMES = 80 };
static const char *system_directory, *save_directory;
static int context = RETRO_SAVESTATE_CONTEXT_NORMAL;
static unsigned cached_input;
static uint64_t video_hash, audio_hash;
static size_t audio_frames;

static uint64_t mix(uint64_t hash, uint64_t value)
{
    return (hash ^ value) * UINT64_C(1099511628211);
}

static bool environment(unsigned command, void *data)
{
    switch (command) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)data = system_directory;
        return system_directory != NULL;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)data = save_directory;
        return save_directory != NULL;
    case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
        *(int *)data = context;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        return *(enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888;
    default:
        return false;
    }
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
    CHECK(width == WIDTH && height == HEIGHT && pitch == WIDTH * sizeof(uint32_t));
    video_hash = UINT64_C(14695981039346656037);
    if (!data)
        return;
    const uint8_t *bytes = data;
    for (size_t i = 0; i < HEIGHT * pitch; ++i)
        video_hash = mix(video_hash, bytes[i]);
}

static size_t batch(const int16_t *data, size_t frames)
{
    CHECK(data);
    audio_hash = UINT64_C(14695981039346656037);
    audio_frames = frames;
    for (size_t i = 0; i < frames * 2; ++i)
        audio_hash = mix(audio_hash, (uint16_t)data[i]);
    return frames;
}

static void poll(void) {}
static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    return port == 0 && device == RETRO_DEVICE_JOYPAD && index == 0 &&
           (cached_input & (1u << id)) != 0;
}

/* One displayed frame. With ahead > 0, the speculative frames run with the
   cached input and the last one is the picture the player sees. */
static void step(unsigned ahead)
{
    video_hash = audio_hash = 0;
    audio_frames = 0;
    retro_run();
    if (!ahead)
        return;
    size_t bytes = retro_serialize_size();
    CHECK(bytes > 0);
    void *state = malloc(bytes);
    CHECK(state && retro_serialize(state, bytes));
    for (unsigned i = 0; i < ahead; ++i) {
        video_hash = audio_hash = 0;
        audio_frames = 0;
        retro_run();
    }
    CHECK(retro_unserialize(state, bytes));
    free(state);
}

static void sequence(const struct retro_game_info *game, unsigned ahead,
                     unsigned press, unsigned hold, uint64_t *video_out,
                     uint64_t *audio_out, size_t *batch_out)
{
    CHECK(retro_load_game(game));
    for (unsigned t = 0; t < FRAMES; ++t) {
        cached_input = t >= press && t < press + hold
                           ? 1u << RETRO_DEVICE_ID_JOYPAD_A : 0;
        step(ahead);
        video_out[t] = video_hash;
        audio_out[t] = audio_hash;
        batch_out[t] = audio_frames;
    }
    retro_unload_game();
}

static bool save_file(void)
{
    DIR *directory = opendir(save_directory);
    bool found = false;
    for (struct dirent *entry; directory && (entry = readdir(directory));) {
        size_t length = strlen(entry->d_name);
        found |= length > 4 && strcmp(entry->d_name + length - 4, ".gsf") == 0;
    }
    if (directory)
        closedir(directory);
    return found;
}

/* The flash payload follows the 72-byte record header. A discarded
   speculative write must leave the original byte at `offset`. */
static bool save_has_byte(size_t offset, uint8_t value)
{
    DIR *directory = opendir(save_directory);
    bool found = false;
    for (struct dirent *entry; directory && (entry = readdir(directory));) {
        size_t length = strlen(entry->d_name);
        if (length <= 4 || strcmp(entry->d_name + length - 4, ".gsf") != 0)
            continue;
        char path[4096];
        snprintf(path, sizeof(path), "%s/%s", save_directory, entry->d_name);
        FILE *file = fopen(path, "rb");
        if (!file)
            continue;
        if (fseek(file, (long)(72 + offset), SEEK_SET) == 0) {
            int byte = fgetc(file);
            found |= byte == value;
        }
        fclose(file);
    }
    if (directory)
        closedir(directory);
    return found;
}

static void clear_save(void)
{
    DIR *directory = opendir(save_directory);
    for (struct dirent *entry; directory && (entry = readdir(directory));) {
        size_t length = strlen(entry->d_name);
        if (length > 4 && strcmp(entry->d_name + length - 4, ".gsf") == 0) {
            char path[4096];
            snprintf(path, sizeof(path), "%s/%s", save_directory, entry->d_name);
            remove(path);
        }
    }
    if (directory)
        closedir(directory);
}

static void flash_run(const struct retro_game_info *game, unsigned ahead,
                      unsigned hold)
{
    clear_save();
    CHECK(retro_load_game(game));
    for (unsigned t = 0; t < FRAMES; ++t) {
        cached_input = t >= 40 && t < 40 + hold
                           ? 1u << RETRO_DEVICE_ID_JOYPAD_A : 0;
        step(ahead);
    }
    cached_input = 0;
    for (unsigned t = 0; t < 120; ++t)
        retro_run();
    retro_unload_game();
}

int main(int argc, char **argv)
{
    CHECK(argc == 6);
    system_directory = argv[1];
    save_directory = argv[2];
    size_t sizes[3];
    unsigned char *carts[3] = {
        read_cart(argv[3], CART_SIZE + 1, &sizes[0]),
        read_cart(argv[4], CART_SIZE + 1, &sizes[1]),
        read_cart(argv[5], CART_SIZE + 1, &sizes[2]),
    };
    for (unsigned i = 0; i < 3; ++i)
        CHECK(carts[i] && sizes[i] == CART_SIZE);

    retro_set_environment(environment);
    retro_set_video_refresh(video);
    retro_set_audio_sample_batch(batch);
    retro_set_input_poll(poll);
    retro_set_input_state(input);
    retro_init();
    CHECK(retro_api_version() == 1);

    struct retro_game_info games[3] = {
        {.data = carts[0], .size = sizes[0]},
        {.data = carts[1], .size = sizes[1]},
        {.data = carts[2], .size = sizes[2]},
    };

    /* A held press: each run-ahead frame is a pure shift of the reference. */
    static uint64_t video[6][FRAMES], audio[6][FRAMES];
    static size_t batches[6][FRAMES];
    for (unsigned n = 0; n <= 5; ++n)
        sequence(&games[0], n, 40, 12, video[n], audio[n], batches[n]);
    for (unsigned n = 1; n <= 5; ++n)
        for (unsigned t = 40; t + n < FRAMES; ++t) {
            CHECK(video[n][t] == video[0][t + n]);
            CHECK(audio[n][t] == audio[0][t + n]);
            CHECK(batches[n][t] == batches[0][t + n]);
        }
    CHECK(video[0][41] == video[0][40]);  /* lag3 is still quiet at 41 */
    CHECK(video[0][42] != video[0][41]);  /* and reacts at 42 */

    /* A one-frame tap. The speculative frames hold the cached input, so the
       guest sees N+1 frames of press. The tap is unchanged while N+1 < d and
       is stretched into a reaction once N+1 reaches d. */
    static uint64_t tap0[FRAMES], tap1[FRAMES], tap2[FRAMES];
    static uint64_t scratch[FRAMES];
    static size_t scratch_batches[FRAMES];
    sequence(&games[0], 0, 40, 1, tap0, scratch, scratch_batches);
    sequence(&games[0], 1, 40, 1, tap1, scratch, scratch_batches);
    sequence(&games[0], 2, 40, 1, tap2, scratch, scratch_batches);
    CHECK(tap0[40] == tap0[41]);          /* d=3: a one-frame tap is missed */
    CHECK(tap1[40] == tap0[40]);          /* N+1=2 < 3: unchanged */
    CHECK(tap2[40] != tap0[40]);          /* N+1=3 = 3: stretched */

    /* d=6: N+1=3 is still below it; N+1=6 reaches it. */
    static uint64_t lag6_0[FRAMES], lag6_2[FRAMES], lag6_5[FRAMES];
    sequence(&games[1], 0, 40, 1, lag6_0, scratch, scratch_batches);
    sequence(&games[1], 2, 40, 1, lag6_2, scratch, scratch_batches);
    sequence(&games[1], 5, 40, 1, lag6_5, scratch, scratch_batches);
    CHECK(lag6_0[40] == lag6_0[41]);
    CHECK(lag6_2[40] == lag6_0[40]);      /* N+1=3 < 6: unchanged */
    CHECK(lag6_5[40] != lag6_0[40]);      /* N+1=6 = 6: stretched */

    /* A speculative flash write must not reach disk. A one-frame tap at
       N+1 == d reacts only inside the discarded window; a held press reacts
       in the retained frame and is saved after the settle delay. */
    flash_run(&games[2], 2, 1);
    CHECK(!save_has_byte(0x78100, 0xFE));
    flash_run(&games[2], 0, 1);
    CHECK(!save_has_byte(0x78100, 0xFE));
    flash_run(&games[2], 0, 12);
    CHECK(save_has_byte(0x78100, 0xFE));

    /* The secondary instance writes nothing. Run one speculative frame so
       the core sees the secondary context on unserialize. */
    clear_save();
    context = RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY;
    flash_run(&games[2], 1, 12);
    CHECK(!save_file());
    context = RETRO_SAVESTATE_CONTEXT_NORMAL;

    /* Save, run one frame, restore, run one frame: the state is identical. */
    CHECK(retro_load_game(&games[0]));
    step(0);
    size_t bytes = retro_serialize_size();
    void *state = malloc(bytes), *later = malloc(bytes), *again = malloc(bytes);
    CHECK(state && later && again && retro_serialize(state, bytes));
    cached_input = 0;
    retro_run();
    CHECK(retro_serialize(later, bytes));
    CHECK(retro_unserialize(state, bytes));
    retro_run();
    CHECK(retro_serialize(again, bytes) && memcmp(later, again, bytes) == 0);
    free(state);
    free(later);
    free(again);
    retro_unload_game();

    retro_deinit();
    for (unsigned i = 0; i < 3; ++i)
        free(carts[i]);
    puts("runahead: pure shift, safe boundary, discarded write and secondary instance passed");
    return 0;
}
