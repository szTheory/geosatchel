#include "pocket.h"
#include "read-cart.h"

#include <inttypes.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static uint64_t digest(uint64_t hash, const gs_frame *frame)
{
    for (size_t i = 0; i < 160 * 152 * 3; ++i)
        hash = (hash ^ frame->rgb24[i]) * UINT64_C(1099511628211);
    for (size_t i = 0; i < frame->audio_frames * 2; ++i) {
        unsigned sample = (uint16_t)frame->stereo[i];
        hash = (hash ^ (sample & 255)) * UINT64_C(1099511628211);
        hash = (hash ^ (sample >> 8)) * UINT64_C(1099511628211);
    }
    return hash;
}

static uint64_t run(gs_machine *m, unsigned char *cart, size_t size)
{
    CHECK(gs_load_diagnostic(m, cart, size) == GS_OK);
    CHECK(m->run.main.pc == 0xff0000 && m->run.main.sr == 0xf800);
    CHECK(m->run.main.sp == 0x100);
    gs_frame frame;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(gs_run_frame(m, i ? GS_A | GS_UP : 0, &frame) == GS_OK);
        CHECK(frame.ticks == (i + 1) * UINT64_C(102485));
        CHECK(frame.audio_frames == (i == 1 ? 801u : 800u));
        CHECK(m->run.trace.first_vblank == 78280);
        CHECK(m->run.trace.irq_tick == 78280 + i * UINT64_C(102485));
        CHECK(m->run.trace.irq_pc == 0x200200 && m->run.trace.irq_count == i + 1);
        CHECK(m->run.main.sp == 0x7000 && m->run.main.sr == 0x8800);
        CHECK(m->run.main.halted && !m->run.sound.nmi);
        CHECK(m->run.trace.sound_request_tick > m->run.trace.irq_tick);
        uint64_t request = m->run.trace.sound_request_tick;
        CHECK(m->run.trace.sound_read_tick == request + 22 + (request & 1));
        if (i == 0) {
            CHECK(frame.stereo[2 * 610] == 0);
            /* The 192-count divider toggles every 192 x 32 ticks,
               or 48 output samples. Check two edges after both sides unmute. */
            int16_t level = frame.stereo[2 * 700];
            CHECK(level == 4096 || level == -4096);
            CHECK(frame.stereo[2 * 748] == -level);
            CHECK(frame.stereo[2 * 796] == level);
        }
        unsigned audible = 0, skew = 0;
        for (size_t n = 0; n < frame.audio_frames; ++n) {
            skew += frame.stereo[2 * n] != frame.stereo[2 * n + 1];
            audible += frame.stereo[2 * n] != 0;
        }
        CHECK(audible > 150 && skew <= (i == 0 ? 1u : 0u));
        const uint8_t *overlap = frame.rgb24 + 3 * (32 * 160 + 32);
        static const uint8_t red[] = {255, 0, 0}, green[] = {0, 255, 0}, blue[] = {0, 0, 255};
        CHECK(memcmp(overlap, i == 2 ? green : red, 3) == 0);
        CHECK(memcmp(overlap + 3 * 16, blue, 3) == 0);
        hash = digest(hash, &frame);
        if (i == 0) {
            CHECK(gs_load_diagnostic(m, cart, 6) == GS_TRUNCATED_CART);
            CHECK(gs_load_diagnostic(m, cart, size - 1) == GS_TRUNCATED_CART);
            cart[0] ^= 1;
            CHECK(gs_load_diagnostic(m, cart, size) == GS_MALFORMED_CART);
            cart[0] ^= 1;
            cart[5] = 2;
            CHECK(gs_load_diagnostic(m, cart, size) == GS_WRONG_PROFILE);
            cart[5] = 1;
            cart[6] = 2;
            CHECK(gs_load_diagnostic(m, cart, size) == GS_UNSUPPORTED_GEOMETRY);
            cart[6] = 1;
        }
    }
    return hash;
}

static void flash(gs_machine *machine, const unsigned char *cart, size_t size)
{
    static const unsigned edges[] = {0, 0x10000, 0x20000, 0x30000, 0x40000,
        0x50000, 0x60000, 0x70000, 0x78000, 0x7a000, 0x7c000, 0x80000};
    gs_frame frame;
    CHECK(gs_load_diagnostic(machine, cart, size) == GS_OK);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x278100) == 0x35);
    CHECK(cart[0x78100] == 0xf7);
    gs_bus_write(machine, 0x278100, 0xff);
    CHECK(gs_bus_read(machine, 0x278100) == 0x35);
    CHECK(gs_bus_read(machine, 0x280000) == 0xff);
    CHECK(gs_bus_read(machine, 0x800000) == 0xff);
    for (unsigned sector = 0; sector + 1 < sizeof(edges) / sizeof(edges[0]); ++sector) {
        CHECK(gs_load_diagnostic(machine, cart, size) == GS_OK);
        gs_bus_write(machine, 0x205555, 0xaa);
        gs_bus_write(machine, 0x202aaa, 0x55);
        gs_bus_write(machine, 0x205555, 0x80);
        gs_bus_write(machine, 0x205555, 0xaa);
        gs_bus_write(machine, 0x202aaa, 0x55);
        gs_bus_write(machine, 0x200000 + edges[sector + 1] - 1, 0x30);
        for (unsigned offset = 0; offset < size; ++offset) {
            int erased = offset >= edges[sector] && offset < edges[sector + 1];
            CHECK(gs_bus_read(machine, 0x200000 + offset) == (erased ? 255 : cart[offset]));
        }
        CHECK(gs_reset(machine) == GS_OK);
        CHECK(gs_bus_read(machine, 0x200000 + edges[sector]) == 0xff);
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    size_t size = 0;
    unsigned char *cart = read_cart(argv[1], GS_CART_BYTES + 1, &size);
    gs_machine *machine = gs_create();
    CHECK(cart && machine);
    gs_frame frame;
    CHECK(gs_run_frame(machine, 0, &frame) == GS_NO_CART);
    uint64_t first = run(machine, cart, size);
    CHECK(run(machine, cart, size) == first);
    CHECK(gs_reset(machine) == GS_OK);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(frame.ticks == 102485);
    free(cart);
    cart = read_cart(argv[2], GS_CART_BYTES + 1, &size);
    CHECK(cart);
    flash(machine, cart, size);
    printf("native: digest=%016" PRIx64 "\n", first);
    free(cart);
    gs_destroy(machine);
    return 0;
}
