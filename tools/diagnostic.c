#include "geosatchel.h"
#include "read-cart.h"

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>

int main(int argc, char **argv)
{
    bool external_firmware = argc == 4 && strcmp(argv[1], "--firmware") == 0;
    if (argc != 2 && !external_firmware) {
        fprintf(stderr, "Usage: %s [--firmware BIOS] CART.ngc\n", argv[0]);
        return 2;
    }
    size_t size = 0;
    unsigned char *cart = read_cart(argv[argc - 1], GS_CART_8MBIT_BYTES + 1, &size);
    gs_machine *machine = gs_create();
    if (!cart || !machine) {
        fprintf(stderr, "Could not read cartridge or allocate machine\n");
        free(cart);
        gs_destroy(machine);
        return 1;
    }
    gs_status status;
    if (external_firmware) {
        size_t firmware_size = 0;
        unsigned char *firmware = read_cart(argv[2], GS_FIRMWARE_BYTES + 1, &firmware_size);
        status = gs_load_color(machine, firmware, firmware_size, cart, size);
        free(firmware);
    } else {
        status = gs_load_diagnostic(machine, cart, size);
    }
    free(cart);
    for (unsigned i = 0; status == GS_OK && i < 3; ++i) {
        gs_frame frame;
        status = gs_run_frame(machine, i ? GS_A : 0, &frame);
        if (status != GS_OK)
            break;
        const uint8_t *pixel = frame.rgb24 + (32 * GS_WIDTH + 32) * 3;
        printf("frame=%u ticks=%" PRIu64 " overlap=#%02x%02x%02x audio_frames=%zu\n",
               i + 1, frame.ticks, (unsigned)pixel[0], (unsigned)pixel[1],
               (unsigned)pixel[2], frame.audio_frames);
    }
    gs_destroy(machine);
    if (status != GS_OK)
        fprintf(stderr, "Diagnostic stopped with status %d\n", status);
    return status == GS_OK ? 0 : 1;
}
