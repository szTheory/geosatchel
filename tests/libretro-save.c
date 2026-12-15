#include <libretro.h>
#include "geosatchel.h"
#include "read-cart.h"

#include <string.h>

static const char *system_directory, *save_directory;
static unsigned button;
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
    unsigned char *cart = read_cart(argv[3], GS_CART_8MBIT_BYTES + 1, &size);
    if (!cart)
        return 2;
    retro_set_environment(environment);
    retro_set_video_refresh(video);
    retro_set_input_state(input);
    retro_init();
    struct retro_game_info game = {.data = cart, .size = size};
    bool loaded = retro_load_game(&game);
    free(cart);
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
