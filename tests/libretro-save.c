#include <libretro.h>
#include "geosatchel.h"
#include "read-cart.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>

static const char *system_directory, *save_directory;
static unsigned button;
static int context;
static uint32_t pixel = UINT32_MAX;

static bool environment(unsigned cmd, void *value)
{
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)value = system_directory;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)value = save_directory;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
        *(int *)value = context;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        return *(const enum retro_pixel_format *)value == RETRO_PIXEL_FORMAT_XRGB8888;
    default:
        return false;
    }
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
    if (data && width == 160 && height == 152 && pitch == width * sizeof(pixel))
        memcpy(&pixel, data, sizeof(pixel));
}

static bool file_ends(const char *suffix)
{
    DIR *directory = opendir(save_directory);
    bool found = false;
    for (struct dirent *entry; directory && (entry = readdir(directory));) {
        size_t length = strlen(entry->d_name), tail = strlen(suffix);
        found |= length > tail && strcmp(entry->d_name + length - tail, suffix) == 0;
    }
    if (directory)
        closedir(directory);
    return found;
}

/* "settle": run-ahead writes flash and takes it back; nothing may reach disk
   until the write has stayed for a while. "secondary": the second run-ahead
   instance writes nothing. */
static int states(const char *mode)
{
    size_t bytes = retro_serialize_size();
    void *state = malloc(bytes);
    bool secondary = strcmp(mode, "secondary") == 0;
    context = secondary ? RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY :
                          RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
    int result = !state || !retro_serialize(state, bytes) ? 1 : 0;
    if (!result && secondary && !retro_unserialize(state, bytes))
        result = 1;
    for (unsigned i = 0; !result && i < 4; ++i)
        retro_run();
    if (!result && file_ends(".gsf"))
        result = 1;
    for (unsigned i = 0; !result && i < 120; ++i)
        retro_run();
    if (!result && file_ends(".gsf") == secondary)
        result = 1;
    /* A load the player asked for keeps a copy of the save it may replace. */
    context = RETRO_SAVESTATE_CONTEXT_NORMAL;
    if (!result && !secondary &&
        (!retro_unserialize(state, bytes) || !file_ends(".gsf.before-state")))
        result = 1;
    free(state);
    return result;
}

static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    return port == 0 && device == RETRO_DEVICE_JOYPAD && index == 0 && id == button;
}

int main(int argc, char **argv)
{
    if (argc != 6)
        return 2;
    system_directory = argv[1];
    save_directory = argv[2];
    button = strcmp(argv[4], "a") == 0 ? RETRO_DEVICE_ID_JOYPAD_A :
             strcmp(argv[4], "b") == 0 ? RETRO_DEVICE_ID_JOYPAD_B : UINT32_MAX;
    size_t size = 0;
    unsigned char *cart = read_cart(argv[3], GS_CART_MAX_BYTES + 1, &size);
    if (!cart)
        return 2;
    retro_set_environment(environment);
    retro_set_video_refresh(video);
    retro_set_input_state(input);
    retro_init();
    struct retro_game_info game = {.data = cart, .size = size};
    bool loaded = retro_load_game(&game);
    free(cart);
    if (loaded && (strcmp(argv[5], "settle") == 0 || strcmp(argv[5], "secondary") == 0)) {
        int result = states(argv[5]);
        retro_deinit();
        return result;
    }
    if (loaded) {
        retro_run();
        retro_run();
    }
    retro_deinit();
    if (strcmp(argv[5], "reject") == 0)
        return loaded ? 1 : 0;
    uint32_t expected = strcmp(argv[5], "red") == 0 ? 0xff0000 : 0;
    if (!loaded || pixel != expected) {
        fprintf(stderr, "loaded=%d pixel=%06x expected=%06x\n", loaded, (unsigned)pixel,
                (unsigned)expected);
        return 1;
    }
    return 0;
}
