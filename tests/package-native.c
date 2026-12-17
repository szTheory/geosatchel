#include "geosatchel.h"
#include "digest.h"
#include "read-cart.h"

#include <inttypes.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

/* The native half of the boot package comparison: the same firmware, cartridge
   and three calls with the same buttons as sdk/consumer/package.c. */
int main(int argc, char **argv)
{
    CHECK(argc == 3);
    size_t firmware_size = 0, cart_size = 0;
    unsigned char *firmware = read_cart(argv[1], GS_FIRMWARE_BYTES + 1, &firmware_size);
    unsigned char *cart = read_cart(argv[2], GS_CART_MAX_BYTES + 1, &cart_size);
    gs_machine *machine = gs_create();
    CHECK(firmware && cart && machine);
    CHECK(gs_load_color(machine, firmware, firmware_size, cart, cart_size) == GS_OK);
    gs_clock clock = {1999, 1, 1, 0, 0, 0};
    CHECK(gs_set_clock(machine, &clock) == GS_OK);
    gs_power_on(machine);
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < 3; ++i) {
        gs_frame frame;
        CHECK(gs_run_frame(machine, i ? 17 : 0, &frame) == GS_OK);
        hash = gs_fingerprint(hash, frame.rgb24, GS_WIDTH * 3, frame.stereo, frame.audio_frames * 2);
    }
    printf("package-native: digest=%016" PRIx64 "\n", hash);
    gs_destroy(machine);
    free(firmware);
    free(cart);
    return 0;
}
