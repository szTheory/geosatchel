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

static void startup_cpu(gs_machine *machine)
{
    static const uint8_t program[] = {
        0x21, 0xa5,                         /* LD A,0xa5 in reset bank */
        0x17, 0x03,                         /* LDF 3 */
        0x40, 0x04, 0, 0, 0,               /* LD XWA,4 */
        0xe8, 0x68,                         /* DEC 8,XWA → 0xfffffffc */
        0xf1, 0x00, 0x41, 0x41,            /* LD (0x4100),A */
        0x17, 0x00,                         /* LDF 0 */
        0xf1, 0x01, 0x41, 0x41,            /* LD (0x4101),A */
        0x47, 0x00, 0x70, 0, 0,            /* LD XSP,0x7000 */
        0xef, 0x6a,                         /* DEC 2,XSP */
        0x44, 0x78, 0x56, 0x34, 0x12,      /* LD XIX,0x12345678 */
        0x34, 0xcd, 0xab,                   /* LD IX,0xabcd */
        0x3c,                               /* PUSH XIX */
        0x5e,                               /* POP XIZ */
        0x1d, 0x00, 0x42, 0x00,            /* CALL 0x004200 */
        0x14,                               /* PUSH A */
        0x21, 0x0f,                         /* LD A,0x0f */
        0x15,                               /* POP A */
        0xc1, 0x00, 0x41, 0x3f, 0xfd,      /* CP (0x4100),0xfd */
        0xf1, 0x00, 0x41, 0xb7,            /* RES 7,(0x4100) */
        0xc7, 0x30, 0xae,                   /* LD A3,6 without switching banks */
        0xc7, 0x31, 0x03, 0x9e,            /* LD W3,0x9e */
        0xd7, 0x32, 0xad,                   /* LD QWA3,5 */
        0xd8, 0x68,                         /* DEC 8,WA in bank zero */
        0x02, 0xd8, 0xd0, 0x03,            /* PUSH SR; XOR WA,WA; POP SR */
        0xc8, 0xd8,                         /* CP W,0 */
        0xf0, 0x38, 0x40,                  /* LD (0x38),W */
        0xc8, 0x03, 0x7f,                  /* LD W,0x7f */
        0x21, 0x01,                         /* LD A,1 */
        0xc9, 0x80,                         /* ADD W,A */
        0x42, 0x01, 0x43, 0x00, 0x00,      /* LD XDE,0x4301 */
        0x21, 0xff,                         /* LD A,-1 */
        0xe3, 0x03, 0xe8, 0xe0, 0x21,      /* LD XBC,(XDE+A) */
        0x1e, 0x01, 0x00,                  /* CALR +1 */
        0x05, 0x0e                         /* HALT; subroutine: RET */
    };
    CHECK(gs_reset(machine) == GS_OK);
    gs_bus_write(machine, 0x38, 0xa5);
    for (unsigned i = 0; i < sizeof(program); ++i)
        gs_bus_write(machine, 0x4000 + i, program[i]);
    gs_bus_write(machine, 0x4200, 0x0e);     /* RET */
    gs_bus_write(machine, 0x4300, 0x11);
    gs_bus_write(machine, 0x4301, 0x22);
    gs_bus_write(machine, 0x4302, 0x33);
    gs_bus_write(machine, 0x4303, 0x44);
    machine->run.main.pc = 0x4000;
    machine->run.main.sr |= 0x0041;          /* Z and C must be preserved. */
    static const unsigned ticks[] = {
        2, 4, 9, 11, 17, 19, 25, 30, 32, 37, 40, 45, 51, 61, 70, 73, 75, 79,
        86, 95, 97, 100, 102, 104, 107, 109, 113, 115, 120, 123, 125, 127,
        132, 134, 143, 153, 162, 168
    };
    for (unsigned i = 0; i < sizeof(ticks) / sizeof(ticks[0]); ++i) {
        machine->run.now = machine->run.main.next;
        gs_main_step(machine);
        CHECK(machine->run.fault.cpu == GS_CPU_NONE);
        CHECK(machine->run.main.next == ticks[i]);
        if (i == 1)
            CHECK(machine->run.main.sr == 0xfb41);
        if (i == 8)
            CHECK(machine->run.main.sr == 0xf841);
        if (ticks[i] == 86)
            CHECK(machine->run.main.sr == 0xf893);
        if (ticks[i] == 109)
            CHECK(machine->run.main.sr == 0xf844);
        if (ticks[i] == 115)
            CHECK(machine->run.main.sr == 0xf842);
    }
    CHECK(gs_bus_read(machine, 0x4100) == 0x7c && gs_bus_read(machine, 0x4101) == 0xa5);
    CHECK(machine->run.main.sr == 0xf894 && machine->run.main.sp == 0x6ffe);
    CHECK(gs_bus_read(machine, 0x38) == 0);
    CHECK(machine->run.main.bank[0][0] == 0x80ff);
    CHECK(machine->run.main.bank[0][1] == UINT32_C(0x44332211));
    CHECK(machine->run.main.bank[3][0] == UINT32_C(0x00059e06));
    CHECK(machine->run.main.index[0] == UINT32_C(0x1234abcd));
    CHECK(machine->run.main.index[2] == UINT32_C(0x1234abcd));
    CHECK(machine->run.main.halted && machine->run.main.pc == 0x4000 + sizeof(program) - 1);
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
    startup_cpu(machine);
    free(cart);
    cart = read_cart(argv[2], GS_CART_BYTES + 1, &size);
    CHECK(cart);
    flash(machine, cart, size);
    printf("native: digest=%016" PRIx64 "\n", first);
    free(cart);
    gs_destroy(machine);
    return 0;
}
