#include "pocket.h"
#include "read-cart.h"

#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

/* Guest RAM offsets: the setup marker, the setup witness and the play sentinel. */
enum { MARKER = 0x2f00, WITNESS = 0x2f10, SENTINEL = 0x2f20 };
/* The backdrop palette entry 0x83e0 as RGB24, indexed by the byte it holds. */
static const uint8_t witness_color[] = {0x22, 0x00, 0x00};
static const uint8_t sentinel_color[] = {0xaa, 0x55, 0x00};

static void frames(gs_machine *machine, unsigned count, uint32_t buttons)
{
    gs_frame frame;
    for (unsigned i = 0; i < count; ++i)
        CHECK(gs_run_frame(machine, buttons, &frame) == GS_OK);
}

/* A reset keeps the battery-backed RAM and clock. The firmware skips setup
   because the marker survives, and the play sentinel still colors the screen.
   A plain reset is the control: it must zero the same three values. */
static void reset_preserves_memory(const unsigned char *firmware, size_t firmware_size,
                                   const unsigned char *cart, size_t cart_size)
{
    gs_machine *machine = gs_create();
    CHECK(machine && gs_load_color(machine, firmware, firmware_size, cart, cart_size) == GS_OK);
    frames(machine, 3, 0);
    frames(machine, 1, GS_A);
    CHECK(machine->run.ram[SENTINEL] == 0x5a);
    machine->run.io[0x91] = 0x99;
    CHECK(gs_reset_preserving_memory(machine) == GS_OK);
    CHECK(machine->run.ram[MARKER] == 0x5a);
    CHECK(machine->run.ram[SENTINEL] == 0x5a);
    CHECK(machine->run.io[0x91] == 0x99);
    frames(machine, 2, 0);
    CHECK(machine->run.ram[WITNESS] == 0x01);
    CHECK(memcmp(machine->run.pixels, sentinel_color, sizeof(sentinel_color)) == 0);
    /* The mutation-by-construction control. */
    CHECK(gs_reset(machine) == GS_OK);
    CHECK(machine->run.ram[MARKER] == 0);
    CHECK(machine->run.ram[SENTINEL] == 0);
    CHECK(machine->run.io[0x91] == 0);
    gs_destroy(machine);
}

int main(int argc, char **argv)
{
    CHECK(argc == 4);
    size_t firmware_size = 0, cart_size = 0, foreign_size = 0;
    unsigned char *firmware = read_cart(argv[1], GS_FIRMWARE_BYTES + 1, &firmware_size);
    unsigned char *cart = read_cart(argv[2], GS_CART_BYTES + 1, &cart_size);
    unsigned char *foreign = read_cart(argv[3], GS_FIRMWARE_BYTES + 1, &foreign_size);
    CHECK(firmware && cart && foreign);
    CHECK(firmware_size == GS_FIRMWARE_BYTES && cart_size == GS_CART_BYTES &&
          foreign_size == GS_FIRMWARE_BYTES);
    /* The foreign firmware is digest-different but behaviorally identical. */
    CHECK(memcmp(firmware, foreign, GS_FIRMWARE_BYTES) != 0);

    static uint8_t state[GS_CONSOLE_BYTES];
    gs_machine *fresh = gs_create();
    CHECK(fresh && gs_load_color(fresh, firmware, firmware_size, cart, cart_size) == GS_OK);

    /* The first call ends before the first vblank, so run a few to be safe. */
    frames(fresh, 3, 0);
    CHECK(fresh->run.ram[WITNESS] == 0x02);
    CHECK(fresh->run.ram[MARKER] == 0x5a);
    CHECK(memcmp(fresh->run.pixels, witness_color, sizeof(witness_color)) == 0);

    /* Holding A records the play sentinel once and mirrors it to the backdrop. */
    frames(fresh, 1, GS_A);
    CHECK(fresh->run.ram[SENTINEL] == 0x5a);

    CHECK(gs_power_off(fresh) == GS_OK);
    CHECK(gs_is_powered_off(fresh));
    CHECK(gs_console_save(fresh, state, sizeof(state)) == GS_OK);

    /* A restored machine takes the setup-skip branch and keeps the sentinel. */
    gs_machine *restored = gs_create();
    CHECK(restored && gs_load_color(restored, firmware, firmware_size, cart, cart_size) == GS_OK);
    CHECK(gs_console_restore(restored, state, sizeof(state)) == GS_OK);
    gs_power_on(restored);
    frames(restored, 2, 0);
    CHECK(restored->run.ram[WITNESS] == 0x01);
    CHECK(restored->run.ram[MARKER] == 0x5a);
    CHECK(restored->run.ram[SENTINEL] == 0x5a);
    CHECK(memcmp(restored->run.pixels, sentinel_color, sizeof(sentinel_color)) == 0);

    /* Without the state the same pair runs setup again: the state flips the branch. */
    gs_machine *control = gs_create();
    CHECK(control && gs_load_color(control, firmware, firmware_size, cart, cart_size) == GS_OK);
    frames(control, 2, 0);
    CHECK(control->run.ram[WITNESS] == 0x02);

    /* The digest-different firmware loads and behaves: setup, sentinel, power-off. */
    gs_machine *wrong = gs_create();
    CHECK(wrong && gs_load_color(wrong, foreign, foreign_size, cart, cart_size) == GS_OK);
    frames(wrong, 3, 0);
    CHECK(wrong->run.ram[WITNESS] == 0x02);
    frames(wrong, 1, GS_A);
    CHECK(wrong->run.ram[SENTINEL] == 0x5a);
    CHECK(gs_power_off(wrong) == GS_OK);
    CHECK(gs_is_powered_off(wrong));

    reset_preserves_memory(firmware, firmware_size, cart, cart_size);

    gs_destroy(wrong);
    gs_destroy(control);
    gs_destroy(restored);
    gs_destroy(fresh);
    free(foreign);
    free(firmware);
    free(cart);
    return 0;
}
