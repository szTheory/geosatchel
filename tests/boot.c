#include "pocket.h"
#include "read-cart.h"

#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    size_t firmware_size = 0, cart_size = 0;
    unsigned char *firmware = read_cart(argv[1], GS_FIRMWARE_BYTES + 1, &firmware_size);
    unsigned char *cart = read_cart(argv[2], GS_CART_BYTES + 1, &cart_size);
    gs_machine *machine = gs_create();
    CHECK(firmware && cart && machine);
    CHECK(firmware_size == GS_FIRMWARE_BYTES && cart_size == GS_CART_BYTES);
    CHECK(gs_load_color(machine, firmware, firmware_size, cart, cart_size) == GS_OK);
    CHECK(machine->run.trace.reset_pc == 0xff0100);
    unsigned char firmware_instruction = firmware[0x102];
    firmware[0x102] = 0x01;
    cart[0x300] = 0x01;
    gs_frame frame;
    static const uint8_t red[] = {255, 0, 0}, green[] = {0, 255, 0};
    const size_t overlap = 3 * (32 * GS_WIDTH + 32);
    /* The first call ends before the first vblank; the second opens with it,
       so the button held since the start is already read in the second. */
    CHECK(gs_run_frame(machine, GS_A, &frame) == GS_OK && frame.ticks == 78280);
    CHECK(memcmp(frame.rgb24 + overlap, red, sizeof(red)) == 0);
    CHECK(gs_run_frame(machine, GS_A, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x4000) == 0xa5);
    CHECK(gs_bus_read(machine, 0x6f82) == GS_A);
    CHECK(gs_bus_read(machine, 0x6f84) == 0x40 && gs_bus_read(machine, 0x6f87) == 1);
    CHECK(gs_bus_read(machine, 0x6f91) == 0x10 && gs_bus_read(machine, 0x6f95) == 0x10);
    CHECK(machine->run.trace.irq_tick == 78280 && machine->run.trace.irq_pc == 0xff0190);
    CHECK(frame.ticks == 78280 + GS_FRAME_TICKS && frame.audio_frames == 801);
    CHECK(memcmp(frame.rgb24 + overlap, green, sizeof(green)) == 0);

    CHECK(gs_load_color(machine, NULL, 0, cart, cart_size) == GS_NO_FIRMWARE);
    CHECK(gs_load_color(machine, firmware, firmware_size - 1, cart, cart_size) ==
          GS_MALFORMED_FIRMWARE);
    firmware[0xff02] = 0;
    CHECK(gs_load_color(machine, firmware, firmware_size, cart, cart_size) ==
          GS_MALFORMED_FIRMWARE);
    firmware[0xff02] = 0xff;
    CHECK(gs_load_color(machine, firmware, firmware_size, cart, cart_size - 1) ==
          GS_TRUNCATED_CART);
    CHECK(gs_load_color(machine, firmware, firmware_size, cart, cart_size + 1) ==
          GS_UNSUPPORTED_GEOMETRY);
    cart[0x23] = 0x01;
    CHECK(gs_load_color(machine, firmware, firmware_size, cart, cart_size) == GS_MALFORMED_CART);
    cart[0x23] = 0; /* monochrome on the Color machine */
    gs_machine *mono = gs_create(); /* leave the running session alone */
    CHECK(mono && gs_load_color(mono, firmware, firmware_size, cart, cart_size) == GS_OK);
    gs_destroy(mono);
    cart[0x23] = 0x10;
    cart[0x1e] = 0x28;
    CHECK(gs_load_color(machine, firmware, firmware_size, cart, cart_size) == GS_MALFORMED_CART);

    CHECK(gs_run_frame(machine, GS_A | GS_RIGHT, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x6f82) == (GS_A | GS_RIGHT));
    CHECK(memcmp(frame.rgb24 + overlap, red, sizeof(red)) == 0);
    CHECK(memcmp(frame.rgb24 + overlap + 8 * 3, green, sizeof(green)) == 0);
    CHECK(gs_reset(machine) == GS_OK && gs_bus_read(machine, 0x4000) == 0);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK && frame.ticks == 78280); /* after a reset the first call is short */
    CHECK(gs_bus_read(machine, 0x4000) == 0xa5);

    /* Replay at a different entry address filled with an unsupported opcode.
       If firmware hardcodes the original entry, this run incorrectly succeeds. */
    firmware[0x102] = firmware_instruction;
    cart[0x1d] = 0x04;
    cart[0x1e] = 0x20;
    cart[0x400] = 0x01;
    CHECK(gs_load_color(machine, firmware, firmware_size, cart, cart_size) == GS_OK);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_GUEST_FAULT);
    gs_guest_fault fault;
    CHECK(gs_get_guest_fault(machine, &fault) && fault.cpu == GS_CPU_TLCS900H &&
          fault.pc == 0x200400 && fault.opcode == 0x01);
    CHECK(frame.ticks != 0 && frame.rgb24 == NULL && frame.stereo == NULL);
    CHECK(gs_reset(machine) == GS_OK && !gs_get_guest_fault(machine, &fault));

    gs_destroy(machine);
    free(firmware);
    free(cart);
    return 0;
}
