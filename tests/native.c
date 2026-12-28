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
    /* A call ends after the last visible line, so the first one is short and
       the machine reaches its first vblank only at the start of the next. */
    CHECK(gs_run_frame(m, 0, &frame) == GS_OK);
    CHECK(frame.ticks == 78280 && frame.audio_frames == 611 && !m->run.trace.irq_count);
    CHECK(frame.stereo[2 * 610] == 0);
    /* The SDK consumer hashes these same three calls: no buttons, then A and Up. */
    hash = digest(hash, &frame);
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(gs_run_frame(m, GS_A | GS_UP, &frame) == GS_OK);
        CHECK(frame.ticks == 78280 + (i + 1) * UINT64_C(102485));
        CHECK(frame.audio_frames == (i == 1 ? 800u : 801u));
        CHECK(m->run.trace.first_vblank == 78280);
        CHECK(m->run.trace.irq_tick == 78280 + i * UINT64_C(102485));
        CHECK(m->run.trace.irq_pc == 0x200200 && m->run.trace.irq_count == i + 1);
        CHECK(m->run.main.sp == 0x7000 && m->run.main.sr == 0x8800);
        CHECK(m->run.main.halted && !m->run.sound.nmi);
        CHECK(m->run.trace.sound_request_tick > m->run.trace.irq_tick);
        uint64_t request = m->run.trace.sound_request_tick;
        CHECK(m->run.trace.sound_read_tick == request + 22 + (request & 1));
        if (i == 0) {
            /* The 192-count divider toggles every 192 x 32 ticks,
               or 48 output samples. Check two edges after both sides unmute. */
            int16_t level = frame.stereo[2 * (700 - 611)];
            CHECK(level == 2048 || level == -2048);
            CHECK(frame.stereo[2 * (748 - 611)] == -level);
            CHECK(frame.stereo[2 * (796 - 611)] == level);
        }
        unsigned audible = 0, skew = 0;
        for (size_t n = 0; n < frame.audio_frames; ++n) {
            skew += frame.stereo[2 * n] != frame.stereo[2 * n + 1];
            audible += frame.stereo[2 * n] != 0;
        }
        CHECK(audible > 150 && skew <= (i == 0 ? 1u : 0u));
        const uint8_t *overlap = frame.rgb24 + 3 * (32 * 160 + 32);
        static const uint8_t green[] = {0, 255, 0}, blue[] = {0, 0, 255};
        /* A press made at the start of a call is read at the vblank that opens it,
           so it shows in that call's picture. */
        CHECK(memcmp(overlap, green, 3) == 0);
        CHECK(memcmp(overlap + 3 * 16, blue, 3) == 0);
        if (i < 2)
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
    gs_flash_mark_saved(machine);
    gs_bus_write(machine, 0x205555, 0x90); /* An ID command needs the unlock. */
    CHECK(gs_bus_read(machine, CART_BASE) == cart[0]);
    gs_bus_write(machine, 0x205555, 0xaa);
    gs_bus_write(machine, 0x202aaa, 0x55);
    gs_bus_write(machine, 0x205555, 0x90);
    static const uint8_t flash_id[] = {0x98, 0xab, 0x02, 0x80};
    for (unsigned i = 0; i < sizeof(flash_id); ++i) {
        CHECK(gs_bus_read(machine, CART_BASE + i) == flash_id[i]);
        CHECK(gs_bus_read(machine, CART_BASE + 0x7c000 + i) == flash_id[i]);
    }
    size_t image_bytes;
    const uint8_t *image = gs_flash_image(machine, &image_bytes);
    CHECK(image_bytes == size && memcmp(image, cart, sizeof(flash_id)) == 0);
    CHECK(!gs_flash_changed(machine));
    gs_bus_write(machine, 0x205555, 0xaa);
    gs_bus_write(machine, 0x202aaa, 0x55);
    CHECK(gs_bus_read(machine, CART_BASE) == flash_id[0]);
    gs_bus_write(machine, 0x205555, 0xf0);
    CHECK(gs_bus_read(machine, CART_BASE) == cart[0]);
    CHECK(!gs_flash_changed(machine));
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

    uint8_t *wide = malloc(GS_CART_8MBIT_BYTES);
    CHECK(wide);
    memcpy(wide, cart, GS_CART_BYTES);
    memcpy(wide + GS_CART_BYTES, cart, GS_CART_BYTES);
    memset(wide + 0x1c, 0, 4);
    wide[0x1c] = 0x40;
    wide[0x1e] = 0x20;
    wide[0x23] = 0x10;
    uint8_t firmware[GS_FIRMWARE_BYTES] = {[0xff02] = 0xff};
    CHECK(gs_load_color(machine, firmware, sizeof(firmware), wide, GS_CART_8MBIT_BYTES) == GS_OK);
    gs_bus_write(machine, 0x205555, 0xaa);
    gs_bus_write(machine, 0x202aaa, 0x55);
    gs_bus_write(machine, 0x205555, 0x90);
    CHECK(gs_bus_read(machine, 0x200001) == 0x2c && gs_bus_read(machine, 0x2fc001) == 0x2c);
    CHECK(gs_bus_read(machine, 0x27c001) == wide[0x7c001]);
    gs_bus_write(machine, 0x205555, 0xf0);
    gs_bus_write(machine, 0x205555, 0xaa);
    gs_bus_write(machine, 0x202aaa, 0x55);
    gs_bus_write(machine, 0x205555, 0x80);
    gs_bus_write(machine, 0x205555, 0xaa);
    gs_bus_write(machine, 0x202aaa, 0x55);
    gs_bus_write(machine, 0x2fa000, 0x30);
    for (size_t offset = 0; offset < GS_CART_8MBIT_BYTES; ++offset) {
        uint8_t expected = offset >= 0xfa000 && offset < 0xfc000 ? 0xff : wide[offset];
        CHECK(gs_bus_read(machine, (uint32_t)(CART_BASE + offset)) == expected);
    }
    CHECK(gs_flash_restore(machine, wide, GS_CART_BYTES) == GS_INVALID_ARGUMENT);
    CHECK(gs_flash_changed(machine) && gs_flash_restore(machine, wide, GS_CART_8MBIT_BYTES) == GS_OK);
    CHECK(!gs_flash_changed(machine) && gs_bus_read(machine, 0x2fa001) == wide[0xfa001]);
    free(wide);
}

static void color_compatibility_palette(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    gs_bus_write(machine, 0x8004, 32);
    gs_bus_write(machine, 0x8118, 0x81);
    gs_bus_write(machine, 0x8012, 2);
    gs_bus_write(machine, 0x83e2, 0x21); /* Background 1 is RGB 112200. */
    gs_bus_write(machine, 0x83f4, 0x43); /* Outside-window color 2 is RGB 334400. */
    gs_bus_write(machine, 0xa011, 0x40); /* Tile 1 starts with pixel value 1. */
    gs_bus_write(machine, 0x9000, 1);    /* Scroll plane 1, second palette, at x=0. */
    gs_bus_write(machine, 0x9001, 0x20);
    gs_bus_write(machine, 0x9802, 1);    /* Scroll plane 2, first palette, at x=8. */
    gs_bus_write(machine, 0x8800, 1);    /* Foreground sprite, second palette, at x=16. */
    gs_bus_write(machine, 0x8801, 0x38);
    gs_bus_write(machine, 0x8802, 16);
    gs_bus_write(machine, 0x810d, 5);
    gs_bus_write(machine, 0x8111, 6);
    gs_bus_write(machine, 0x8105, 7);
    gs_bus_write(machine, 0x8283, 0x0f); /* Normal color mode sentinel for plane 1. */
    gs_bus_write(machine, 0x83ba, 0x0f);
    gs_bus_write(machine, 0x83cd, 0x0f);
    gs_bus_write(machine, 0x839e, 0xf0);

    gs_bus_write(machine, 0x87e2, 0x80);
    CHECK(gs_bus_read(machine, 0x87e2) == 0);
    gs_draw_line(machine, 0);
    const uint8_t *rgb = machine->run.pixels;
    static const uint8_t red[] = {255, 0, 0}, green[] = {0, 255, 0}, blue[] = {0, 0, 255};
    static const uint8_t background[] = {17, 34, 0}, outside[] = {51, 68, 0};
    CHECK(memcmp(rgb, blue, 3) == 0);

    gs_bus_write(machine, 0x87f0, 0xaa);
    gs_bus_write(machine, 0x87e2, 0xff);
    CHECK(gs_bus_read(machine, 0x87e2) == 0x80);
    gs_draw_line(machine, 0);
    CHECK(memcmp(rgb, red, 3) == 0);
    CHECK(memcmp(rgb + 3 * 8, blue, 3) == 0);
    CHECK(memcmp(rgb + 3 * 16, green, 3) == 0);
    CHECK(memcmp(rgb + 3 * 17, background, 3) == 0);
    CHECK(memcmp(rgb + 3 * 32, outside, 3) == 0);
}

static void sound_load_word(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    static const uint8_t program[] = {
        0x2a, 0x50, 0x01,        /* LD HL,($0150) */
        0xed, 0x63, 0x52, 0x01,  /* LD ($0152),HL */
        0xed, 0x4b, 0x52, 0x01   /* LD BC,($0152) */
    };
    memcpy(machine->run.ram + 0x3000, program, sizeof(program));
    gs_bus_write(machine, 0x7150, 0x37);
    gs_bus_write(machine, 0x7151, 0xa1);
    gs_bus_write(machine, 0xb9, 0x55);
    gs_sound_cpu *cpu = &machine->run.sound;
    cpu->flags = 0xd7;
    gs_sound_step(machine);
    CHECK(machine->run.fault.cpu == GS_CPU_NONE);
    CHECK(cpu->pc == 3 && cpu->next == 32 && cpu->flags == 0xd7);
    CHECK(cpu->gpr[4] == 0xa1 && cpu->gpr[5] == 0x37);
    machine->run.now = cpu->next;
    gs_sound_step(machine);
    CHECK(cpu->pc == 7 && cpu->next == 72 && cpu->flags == 0xd7);
    CHECK(gs_bus_read(machine, 0x7152) == 0x37 && gs_bus_read(machine, 0x7153) == 0xa1);
    machine->run.now = cpu->next;
    gs_sound_step(machine);
    CHECK(machine->run.fault.cpu == GS_CPU_NONE);
    CHECK(cpu->pc == 11 && cpu->next == 112 && cpu->flags == 0xd7);
    CHECK(cpu->gpr[0] == 0xa1 && cpu->gpr[1] == 0x37);
}

static void power_and_battery(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sp = 0x7000;
    gs_bus_write(machine, 0x4000, 0x05); /* HALT */
    gs_bus_write(machine, 0x4001, 0x05);
    gs_bus_write(machine, 0x4002, 0x05);
    gs_bus_write(machine, 0x4100, 0x07); /* RETI */
    gs_bus_write(machine, 0x4200, 0x07);
    const uint8_t power_vector[4] = {0x00, 0x41, 0x00, 0x00};
    const uint8_t adc_vector[4] = {0x00, 0x42, 0x00, 0x00};
    uint8_t saved_power[4], saved_adc[4];
    memcpy(saved_power, machine->firmware + 0xff20, sizeof(saved_power));
    memcpy(saved_adc, machine->firmware + 0xff70, sizeof(saved_adc));
    memcpy(machine->firmware + 0xff20, power_vector, sizeof(power_vector));
    memcpy(machine->firmware + 0xff70, adc_vector, sizeof(adc_vector));

    gs_frame frame;
    CHECK(gs_run_frame(machine, GS_POWER | GS_A, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0xb0) == GS_A && gs_bus_read(machine, 0xb1) == 3);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(cpu->halted && machine->run.trace.irq_count == 0);
    gs_bus_write(machine, 0xb3, 4);
    CHECK(gs_run_frame(machine, GS_POWER, &frame) == GS_OK);
    CHECK(cpu->halted && machine->run.trace.irq_count == 0);
    uint64_t released = frame.ticks;
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0xb1) == 2);
    CHECK(machine->run.trace.irq_count == 1 && machine->run.trace.irq_tick == released);
    CHECK(machine->run.trace.irq_pc == 0x4100);
    CHECK(cpu->halted && cpu->pc == 0x4002 && cpu->sr == 0xf800 && cpu->sp == 0x7000);

    cpu->sr = 0x8800;
    gs_bus_write(machine, 0x70, 0xe0); /* Latch priority 6, with no pending interrupt. */
    CHECK(gs_bus_read(machine, 0x70) == 0x60);
    gs_bus_write(machine, 0x6d, 4); /* Start a fast single conversion on AN0. */
    CHECK((gs_bus_read(machine, 0x6d) & 0xc0) == 0x40);
    uint64_t conversion_started = frame.ticks;
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(machine->run.trace.irq_count == 2);
    CHECK(machine->run.trace.irq_tick == conversion_started + 160);
    CHECK(machine->run.trace.irq_pc == 0x4200);
    CHECK(cpu->halted && cpu->pc == 0x4003 && cpu->sr == 0x8800 && cpu->sp == 0x7000);
    CHECK((gs_bus_read(machine, 0x6d) & 0xc0) == 0x80);
    CHECK(gs_bus_read(machine, 0x60) == 0xff && gs_bus_read(machine, 0x61) == 0xff);
    CHECK((gs_bus_read(machine, 0x6d) & 0xc0) == 0);
    memcpy(machine->firmware + 0xff20, saved_power, sizeof(saved_power));
    memcpy(machine->firmware + 0xff70, saved_adc, sizeof(saved_adc));
}

static void main_timers(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sp = 0x7000;
    cpu->sr = 0x8800;
    cpu->halted = true;
    gs_bus_write(machine, 0x4000, 0x05); /* HALT after each return. */
    gs_bus_write(machine, 0x4001, 0x05);
    static const uint8_t timer0_handler[] = {0xc1, 0x00, 0x43, 0x61, 0x07}; /* INC 1,($4300); RETI */
    static const uint8_t timer1_handler[] = {0xc1, 0x01, 0x43, 0x61, 0x07}; /* INC 1,($4301); RETI */
    memcpy(machine->run.ram + 0x100, timer0_handler, sizeof(timer0_handler));
    memcpy(machine->run.ram + 0x200, timer1_handler, sizeof(timer1_handler));
    static const uint8_t vectors[] = {0x00, 0x41, 0x00, 0x00, 0x00, 0x42, 0x00, 0x00};
    uint8_t saved_vectors[sizeof(vectors)];
    memcpy(saved_vectors, machine->firmware + 0xff40, sizeof(vectors));
    memcpy(machine->firmware + 0xff40, vectors, sizeof(vectors));

    gs_bus_write(machine, 0x73, 0xbb);
    CHECK(gs_bus_read(machine, 0x73) == 0x33); /* Software cannot set pending flags. */
    gs_bus_write(machine, 0x22, 30);
    gs_bus_write(machine, 0x23, 40);
    gs_bus_write(machine, 0x24, 0x0b); /* Independent clocks, both every 2048 ticks. */
    gs_frame frame;
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK && frame.ticks == 78280);
    gs_bus_write(machine, 0x20, 0x83);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x4300) == 1 && gs_bus_read(machine, 0x4301) == 1);
    CHECK(machine->run.trace.irq_count == 2 && machine->run.trace.irq_tick == 78280 + 81920);
    CHECK(gs_bus_read(machine, 0x73) == 0x33 && cpu->sp == 0x7000);
    gs_bus_write(machine, 0x20, 0x80);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(machine->run.trace.irq_count == 2);
    memcpy(machine->firmware + 0xff40, saved_vectors, sizeof(vectors));
}

/* Timers 2 and 3 are a second pair with their own interrupts and priority
   register. */
static void upper_main_timers(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sp = 0x7000;
    cpu->sr = 0x8800;
    cpu->halted = true;
    gs_bus_write(machine, 0x4000, 0x05); /* HALT after each return. */
    gs_bus_write(machine, 0x4001, 0x05);
    static const uint8_t timer2_handler[] = {0xc1, 0x00, 0x43, 0x61, 0x07}; /* INC 1,($4300); RETI */
    static const uint8_t timer3_handler[] = {0xc1, 0x01, 0x43, 0x61, 0x07}; /* INC 1,($4301); RETI */
    memcpy(machine->run.ram + 0x100, timer2_handler, sizeof(timer2_handler));
    memcpy(machine->run.ram + 0x200, timer3_handler, sizeof(timer3_handler));
    static const uint8_t vectors[] = {0x00, 0x41, 0x00, 0x00, 0x00, 0x42, 0x00, 0x00};
    uint8_t saved_vectors[sizeof(vectors)];
    memcpy(saved_vectors, machine->firmware + 0xff48, sizeof(vectors));
    memcpy(machine->firmware + 0xff48, vectors, sizeof(vectors));

    gs_bus_write(machine, 0x74, 0xbb);
    CHECK(gs_bus_read(machine, 0x74) == 0x33); /* Software cannot set pending flags. */
    gs_bus_write(machine, 0x26, 30);
    gs_bus_write(machine, 0x27, 40);
    gs_bus_write(machine, 0x28, 0x0b); /* Independent clocks, both every 2048 ticks. */
    gs_frame frame;
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK && frame.ticks == 78280);
    gs_bus_write(machine, 0x20, 0x8c);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x4300) == 1 && gs_bus_read(machine, 0x4301) == 1);
    CHECK(machine->run.trace.irq_count == 2 && machine->run.trace.irq_tick == 78280 + 81920);
    CHECK(gs_bus_read(machine, 0x74) == 0x33 && cpu->sp == 0x7000);
    gs_bus_write(machine, 0x20, 0x80);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(machine->run.trace.irq_count == 2);

    /* A masked match stays pending until a zero is written to its flag. */
    CHECK(gs_reset(machine) == GS_OK);
    cpu->halted = true;
    gs_bus_write(machine, 0x26, 1);
    gs_bus_write(machine, 0x27, 2);
    gs_bus_write(machine, 0x28, 0x01); /* Timer 3 counts timer 2's matches. */
    gs_bus_write(machine, 0x20, 0x8c);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x74) == 0x88);
    gs_bus_write(machine, 0x74, 0x80);
    CHECK(gs_bus_read(machine, 0x74) == 0x80);

    /* Micro DMA started by vector 12h or 13h takes the place of the interrupt,
       and stopping a timer clears its count. */
    CHECK(gs_reset(machine) == GS_OK);
    cpu->halted = true;
    for (unsigned channel = 0; channel < 2; ++channel) {
        cpu->dma_mode[channel] = 0x14;      /* count the transfers */
        cpu->dma_count[channel] = 0xffff;
        gs_bus_write(machine, 0x7c + channel, 0x12 + channel);
    }
    gs_bus_write(machine, 0x26, 100);
    gs_bus_write(machine, 0x27, 100);
    gs_bus_write(machine, 0x28, 0x05);      /* both every 128 ticks */
    gs_bus_write(machine, 0x20, 0x8c);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK); /* 611 counts */
    CHECK(cpu->dma_source[0] == 6 && cpu->dma_source[1] == 6);
    CHECK(gs_bus_read(machine, 0x74) == 0);
    CHECK(machine->run.timer_count[2] == 11 && machine->run.timer_count[3] == 11);
    gs_bus_write(machine, 0x20, 0x80);
    CHECK(machine->run.timer_count[2] == 0 && machine->run.timer_count[3] == 0);
    memcpy(machine->firmware + 0xff48, saved_vectors, sizeof(vectors));
}

/* Games play voice clips from a timer 2 interrupt that writes the DACs, and
   the handler stops its own timer after the last sample. The game waits for
   that run bit to clear before it accepts a button. */
static void sample_timer_ends_a_wait(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sp = 0x7000;
    cpu->sr = 0x8800;
    static const uint8_t wait[] = {
        0xf0, 0x20, 0xca,                   /* BIT 2,($20) */
        0x6e, 0xfb,                         /* JR NZ, back to the test */
        0xf1, 0x02, 0x43, 0x00, 0x5a,       /* LD ($4302),$5a */
        0x05                                /* HALT */
    };
    static const uint8_t handler[] = {
        0xc1, 0x00, 0x43, 0x61,             /* INC 1,($4300) */
        0xc1, 0x00, 0x43, 0x3f, 0x05,       /* CP ($4300),5 */
        0x6e, 0x04,                         /* JR NZ, to RETI */
        0xc0, 0x20, 0x3c, 0xfb,             /* AND ($20),$fb */
        0x07                                /* RETI */
    };
    memcpy(machine->run.ram, wait, sizeof(wait));
    memcpy(machine->run.ram + 0x100, handler, sizeof(handler));
    static const uint8_t vector[] = {0x00, 0x41, 0x00, 0x00};
    uint8_t saved_vector[sizeof(vector)];
    memcpy(saved_vector, machine->firmware + 0xff48, sizeof(vector));
    memcpy(machine->firmware + 0xff48, vector, sizeof(vector));

    gs_bus_write(machine, 0x74, 0x05);
    gs_bus_write(machine, 0x26, 6);
    gs_bus_write(machine, 0x28, 0x01);      /* 8 kHz */
    gs_bus_write(machine, 0x20, 0x84);
    gs_frame frame;
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x4302) == 0x5a);
    CHECK(gs_bus_read(machine, 0x4300) == 5 && machine->run.trace.irq_count == 5);
    CHECK(gs_bus_read(machine, 0x20) == 0x80);
    memcpy(machine->firmware + 0xff48, saved_vector, sizeof(vector));
}

static void sound_timer(gs_machine *machine)
{
    static const uint8_t boot[] = {
        0x31, 0x00, 0x10, 0xed, 0x56,   /* LD SP,$1000; IM 1 */
        0xfb, 0x3e, 0x2a, 0x76,         /* EI; LD A,$2a; HALT */
        0xc3, 0x08, 0x00                /* JP back to HALT */
    };
    static const uint8_t irq[] = {
        0x32, 0xf0, 0x00,                /* LD ($f0),A */
        0x21, 0xf1, 0x00, 0x34,          /* LD HL,$f1; INC (HL) */
        0xd3, 0x00, 0xfb, 0xed, 0x4d    /* OUT (0),A; EI; RETI */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram + 0x3000, boot, sizeof(boot));
    memcpy(machine->run.ram + 0x3038, irq, sizeof(irq));
    machine->run.main.halted = true;
    gs_bus_write(machine, 0xb9, 0x55);
    gs_bus_write(machine, 0x25, 0xa0);    /* Clear TO3, toggle on compare. */
    gs_bus_write(machine, 0x27, 3);
    gs_bus_write(machine, 0x28, 4);       /* Timer 3 uses T1, every 128 main ticks. */
    gs_bus_write(machine, 0x20, 0x88);    /* Timer 3 and prescaler run. */
    gs_frame frame;
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x70f0) == 0x2a);
    /* Rising edges at ticks 383 + 768*n, 102 of them before the short first
       call ends. The handler must acknowledge each IRQ and restore its stack
       without a second entry on RETI. */
    CHECK(gs_bus_read(machine, 0x70f1) == 102);
    CHECK(machine->run.sound.sp == 0x1000 && machine->run.sound.halted);
    gs_bus_write(machine, 0x20, 0x80);    /* Stop Timer 3; prescaler still runs. */
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x70f1) == 102);

    /* Queue an edge before EI. The next instruction must finish loading A
       before the interrupt handler copies it to shared RAM. */
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram + 0x3000, boot, sizeof(boot));
    memcpy(machine->run.ram + 0x3038, irq, sizeof(irq));
    machine->run.main.halted = true;
    gs_bus_write(machine, 0xb9, 0x55);
    gs_bus_write(machine, 0x25, 0x40);   /* Force TO3 high. */
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(gs_bus_read(machine, 0x70f0) == 0x2a && gs_bus_read(machine, 0x70f1) == 1);
}

static void sound_nmi(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    gs_bus_write(machine, 0xb9, 0x55);
    gs_sound_cpu *cpu = &machine->run.sound;
    cpu->sp = 0x1000;
    cpu->iff1 = cpu->iff2 = true;
    gs_bus_write(machine, 0x7066, 0xed);
    gs_bus_write(machine, 0x7067, 0x45); /* RETN */

    gs_bus_write(machine, 0xba, 0);
    gs_sound_step(machine);
    CHECK(cpu->pc == 0x66 && cpu->next == 22 && !cpu->iff1 && cpu->iff2);
    gs_bus_write(machine, 0xba, 0);
    machine->run.now = cpu->next;
    gs_sound_step(machine);
    CHECK(cpu->pc == 0x66 && cpu->next == 44 && cpu->sp == 0x0ffc && !cpu->iff1 && cpu->iff2);
    machine->run.now = cpu->next;
    gs_sound_step(machine);
    CHECK(cpu->pc == 0x66 && cpu->next == 72 && cpu->sp == 0x0ffe && cpu->iff1);
    machine->run.now = cpu->next;
    gs_sound_step(machine);
    CHECK(cpu->pc == 0 && cpu->sp == 0x1000 && cpu->iff1 && cpu->iff2);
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

static void decimal_adjust(gs_machine *machine)
{
    static const struct {
        uint8_t code[3];
        uint8_t length, before, flags, after, result_flags;
    } cases[] = {
        {{0xc9, 0x10}, 2, 0x6c, 0x00, 0x72, 0x14}, /* 59 + 13 */
        {{0xc9, 0x10}, 2, 0x0f, 0x12, 0x09, 0x06}, /* 10 - 1 */
        {{0xc9, 0x10}, 2, 0xff, 0x93, 0x99, 0x87}, /* 0 - 1 */
        {{0xc7, 0xe0, 0x10}, 3, 0x9a, 0x00, 0x00, 0x55} /* 99 + 1 */
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        CHECK(gs_reset(machine) == GS_OK);
        memcpy(machine->run.ram, cases[i].code, cases[i].length);
        gs_main_cpu *cpu = &machine->run.main;
        cpu->pc = 0x4000;
        cpu->sr = 0xf800 | cases[i].flags;
        cpu->bank[0][0] = UINT32_C(0x12345600) | cases[i].before;
        gs_main_step(machine);
        CHECK(machine->run.fault.cpu == GS_CPU_NONE);
        CHECK(cpu->pc == 0x4000u + cases[i].length && cpu->next == 2u + cases[i].length);
        CHECK(cpu->bank[0][0] == (UINT32_C(0x12345600) | cases[i].after));
        CHECK(cpu->sr == (0xf800 | cases[i].result_flags));
    }
}

static void byte_set_condition(gs_machine *machine)
{
    static const uint8_t program[] = {
        0xc9, 0x76,       /* SCC Z,A */
        0xc7, 0xe5, 0x7e /* SCC NZ,B using an explicit register selector */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram, program, sizeof(program));
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sr = 0xf8d7;
    cpu->bank[0][0] = UINT32_C(0x123456aa);
    cpu->bank[0][1] = UINT32_C(0x89abcdef);
    gs_main_step(machine);
    CHECK(machine->run.fault.cpu == GS_CPU_NONE);
    CHECK(cpu->pc == 0x4002 && cpu->next == 2 && cpu->sr == 0xf8d7);
    CHECK(cpu->bank[0][0] == UINT32_C(0x12345601));
    machine->run.now = cpu->next;
    gs_main_step(machine);
    CHECK(machine->run.fault.cpu == GS_CPU_NONE);
    CHECK(cpu->pc == 0x4005 && cpu->next == 5 && cpu->sr == 0xf8d7);
    CHECK(cpu->bank[0][1] == UINT32_C(0x89ab00ef));
}

static void word_register_and(gs_machine *machine)
{
    static const uint8_t program[] = {
        0xd7, 0x02, 0xc4, /* AND IX,QWA0 */
        0xdc, 0xc1        /* AND BC,IX */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram, program, sizeof(program));
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sr = 0xf803;
    cpu->index[0] = UINT32_C(0x1234c103);
    cpu->bank[0][0] = UINT32_C(0x81002222);
    cpu->bank[0][1] = UINT32_C(0x56784002);
    gs_main_step(machine);
    CHECK(machine->run.fault.cpu == GS_CPU_NONE);
    CHECK(cpu->pc == 0x4003 && cpu->next == 3 && cpu->sr == 0xf894);
    CHECK(cpu->index[0] == UINT32_C(0x12348100));
    CHECK(cpu->bank[0][0] == UINT32_C(0x81002222));
    machine->run.now = cpu->next;
    gs_main_step(machine);
    CHECK(machine->run.fault.cpu == GS_CPU_NONE);
    CHECK(cpu->pc == 0x4005 && cpu->next == 5 && cpu->sr == 0xf854);
    CHECK(cpu->bank[0][1] == UINT32_C(0x56780000));
}

static void boot_arithmetic(gs_machine *machine)
{
    static const uint8_t program[] = {
        0x13,                   /* ZCF */
        0x13,                   /* ZCF with Z set */
        0x93, 0x49,             /* MULS XBC,(XHL) */
        0x9b, 2, 0x44,          /* MUL XIX,(XHL+2) */
        0xec, 0xa1,             /* SUB XBC,XIX */
        0xda, 0x58,             /* DIVS XWA,DE */
        0xd9, 0x0b, 0xff, 0xff, /* DIVS XBC,-1 */
        0xda, 0xe8, 4,          /* RLC DE,4 */
        0xda, 0xf9,             /* RRC DE,A */
        0x83, 0x79              /* RRC (XHL) */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram, program, sizeof(program));
    gs_bus_write(machine, 0x4100, 0xfe);
    gs_bus_write(machine, 0x4101, 0xff);
    gs_bus_write(machine, 0x4102, 2);
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sr = 0xf813;
    cpu->bank[0][1] = UINT32_C(0xaabbfffd);
    cpu->bank[0][2] = UINT32_C(0x56780003);
    cpu->bank[0][3] = 0x4100;
    cpu->index[0] = 0xfffe;
    static const unsigned ticks[] = {2, 4, 18, 35, 37, 63, 89, 93, 97, 103};
    for (unsigned i = 0; i < sizeof(ticks) / sizeof(ticks[0]); ++i) {
        machine->run.now = cpu->next;
        gs_main_step(machine);
        CHECK(machine->run.fault.cpu == GS_CPU_NONE && cpu->next == ticks[i]);
        switch (i) {
        case 0:
            CHECK(cpu->sr == 0xf811);
            cpu->sr = 0xf853;
            break;
        case 1: CHECK(cpu->sr == 0xf850); break;
        case 2: CHECK(cpu->bank[0][1] == 6 && cpu->sr == 0xf850); break;
        case 3: CHECK(cpu->index[0] == 0x1fffc && cpu->sr == 0xf850); break;
        case 4:
            CHECK(cpu->bank[0][1] == UINT32_C(0xfffe000a) && cpu->sr == 0xf883);
            cpu->bank[0][0] = UINT32_C(0xfffffff6); /* -10 */
            cpu->bank[0][1] = UINT32_C(0x80000000);
            break;
        case 5: CHECK(cpu->bank[0][0] == UINT32_C(0xfffffffd) && cpu->sr == 0xf883); break;
        case 6:
            CHECK(cpu->bank[0][1] == 0 && cpu->sr == 0xf887);
            cpu->bank[0][0] = 4;
            cpu->bank[0][2] = UINT32_C(0x56789001);
            gs_bus_write(machine, 0x4100, 1);
            break;
        case 7: CHECK(cpu->bank[0][2] == UINT32_C(0x56780019) && cpu->sr == 0xf801); break;
        case 8: CHECK(cpu->bank[0][2] == UINT32_C(0x56789001) && cpu->sr == 0xf881); break;
        case 9: CHECK(gs_bus_read(machine, 0x4100) == 0x80 && cpu->sr == 0xf881); break;
        }
    }
}

static void gameplay_arithmetic(gs_machine *machine)
{
    static const uint8_t program[] = {
        0xc9, 0x0b, 0x03,               /* DIVS WA,3 */
        0xd9, 0x52,                     /* DIV XDE,BC */
        0xe7, 0x38, 0x03, 8, 0, 2, 0,   /* LD XDE3,$20008 */
        0xe7, 0x3c, 0x9a,               /* LD XHL3,XDE */
        0xe7, 0x38, 0xf2,               /* CP XDE,XDE3 */
        0xc9, 0x09, 0xfe,               /* MULS WA,-2 */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram, program, sizeof(program));
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sr = 0xf815;
    cpu->bank[0][0] = UINT32_C(0x5678ffe5); /* -27 in WA. */
    cpu->bank[0][1] = 5;
    cpu->bank[0][2] = 42;
    gs_main_step(machine);
    CHECK(cpu->next == 18 && cpu->bank[0][0] == UINT32_C(0x567800f7) && cpu->sr == 0xf811);
    machine->run.now = cpu->next;
    gs_main_step(machine);
    CHECK(cpu->next == 41 && cpu->bank[0][2] == 0x20008 && cpu->bank[0][1] == 5);
    machine->run.now = cpu->next;
    gs_main_step(machine);
    CHECK(cpu->next == 48 && cpu->bank[3][2] == 0x20008);
    machine->run.now = cpu->next;
    gs_main_step(machine);
    CHECK(cpu->next == 51 && cpu->bank[3][3] == 0x20008);
    machine->run.now = cpu->next;
    gs_main_step(machine);
    CHECK(cpu->next == 54 && cpu->sr == 0xf842 && machine->run.fault.cpu == GS_CPU_NONE);
    machine->run.now = cpu->next;
    gs_main_step(machine);
    CHECK(cpu->next == 64 && cpu->bank[0][0] == UINT32_C(0x56780012));
    CHECK(cpu->sr == 0xf842 && machine->run.fault.cpu == GS_CPU_NONE);
}

static void sound_indexed_operands(gs_machine *machine)
{
    static const uint8_t program[] = {
        0xdd, 0xb6, 0xff, /* OR (IX-1) */
        0xfd, 0xbe, 0x02, /* CP (IY+2) */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram + 0x3000, program, sizeof(program));
    gs_bus_write(machine, 0xb9, 0x55);
    gs_sound_cpu *cpu = &machine->run.sound;
    cpu->ix = 0x0180;
    cpu->iy = 0x01fe;
    cpu->gpr[7] = 0x01;
    gs_bus_write(machine, 0x717f, 0x28);
    gs_bus_write(machine, 0x7200, 0x29);
    gs_sound_step(machine);
    CHECK(cpu->pc == 3 && cpu->next == 38 && cpu->gpr[7] == 0x29 && cpu->flags == 0x28);
    machine->run.now = cpu->next;
    gs_sound_step(machine);
    CHECK(cpu->pc == 6 && cpu->next == 76 && cpu->gpr[7] == 0x29 && cpu->flags == 0x6a);
    CHECK(machine->run.fault.cpu == GS_CPU_NONE);
}

static void software_interrupt(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    uint8_t saved_vector[4];
    static const uint8_t vector[] = {0x00, 0x42, 0x00, 0x00};
    memcpy(saved_vector, machine->firmware + 0xff04, sizeof(saved_vector));
    memcpy(machine->firmware + 0xff04, vector, sizeof(vector));
    gs_bus_write(machine, 0x4000, 0xf9); /* SWI 1 */
    gs_bus_write(machine, 0x4200, 0x07); /* RETI */
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sp = 0x7000;
    cpu->sr = 0xc341;
    gs_main_step(machine);
    CHECK(machine->run.fault.cpu == GS_CPU_NONE);
    CHECK(cpu->pc == 0x4200 && cpu->sp == 0x6ffa && cpu->next == 19);
    CHECK(cpu->sr == 0xc341 && gs_bus_read(machine, 0x6ffa) == 0x41);
    CHECK(gs_bus_read(machine, 0x6ffb) == 0xc3 && gs_bus_read(machine, 0x6ffc) == 1);
    machine->run.now = cpu->next;
    cpu->sr = 0x8000;
    gs_main_step(machine);
    CHECK(cpu->pc == 0x4001 && cpu->sp == 0x7000 && cpu->sr == 0xc341 && cpu->next == 31);
    memcpy(machine->firmware + 0xff04, saved_vector, sizeof(saved_vector));
}

static void block_cpu(gs_machine *machine)
{
    static const uint8_t program[] = {
        0x47, 0x00, 0x6e, 0, 0,       /* LD XSP,$6e00 */
        0x44, 0x00, 0x41, 0, 0,       /* LD XIX,$4100 */
        0x45, 0x00, 0x42, 0, 0,       /* LD XIY,$4200 */
        0x31, 2, 0,                   /* LD BC,2 */
        0x95, 0x11,                   /* LDIRW (XIX+),(XIY+) */
        0x44, 0x00, 0x41, 0, 0,       /* LD XIX,$4100 */
        0x30, 0xbe, 0xba,              /* LD WA,$babe */
        0x31, 3, 0,                   /* LD BC,3 */
        0x94, 0x15,                   /* CPIRW WA,(XIX+) */
        0xd8, 0x2e, 0x24,              /* LDC DMAC1,WA */
        0x42, 0, 0, 0xa5, 0xa5,       /* LD XDE,$a5a50000 */
        0xda, 0x2f, 0x24,              /* LDC DE,DMAC1 */
        0xf5, 0xf1, 0x50,              /* LD (XIX+),WA; step 2 */
        0xe4, 0xf2, 0x23,              /* LD XHL,(-XIX); step 4 */
        0x45, 0x00, 0x43, 0, 0,       /* LD XIY,$4300 */
        0xb5, 0xe0,                   /* CALL F,(XIY) */
        0xb5, 0xe6,                   /* CALL Z,(XIY) */
        0x05                          /* HALT */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram, program, sizeof(program));
    static const uint8_t words[] = {0x34, 0x12, 0xbe, 0xba};
    memcpy(machine->run.ram + 0x200, words, sizeof(words));
    gs_bus_write(machine, 0x4300, 0x0e); /* RET */
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    static const unsigned ticks[] = {
        5, 10, 15, 18, 25, 33, 38, 41, 44, 50, 57, 60, 65, 68, 73, 80,
        85, 89, 101, 110, 116
    };
    for (unsigned i = 0; i < sizeof(ticks) / sizeof(ticks[0]); ++i) {
        machine->run.now = cpu->next;
        gs_main_step(machine);
        CHECK(machine->run.fault.cpu == GS_CPU_NONE && cpu->next == ticks[i]);
        if (i == 17)
            CHECK(cpu->sp == 0x6e00);
        if (i == 18)
            CHECK(cpu->sp == 0x6dfc && cpu->pc == 0x4300);
    }
    CHECK(memcmp(machine->run.ram + 0x100, words, sizeof(words)) == 0);
    CHECK(cpu->bank[0][1] == 1 && (cpu->sr & 0xff) == 0x46);
    CHECK(cpu->dma_count[1] == 0xbabe && cpu->dma_count[0] == 0);
    CHECK(cpu->bank[0][2] == UINT32_C(0xa5a5babe));
    CHECK(cpu->bank[0][3] == UINT32_C(0xbabebabe) && cpu->index[0] == 0x4102);
    CHECK(cpu->halted && cpu->sp == 0x6e00 && cpu->pc == 0x4000 + sizeof(program));
}

/* Each case runs one instruction from RAM. XWA, XBC, XDE, XHL, the low flags
   and the four RAM bytes at 0x4800 are given before and expected after. */
typedef struct {
    uint8_t code[6], length;
    uint32_t before[4];
    uint8_t flags;
    uint32_t memory;
    uint32_t after[4];
    uint8_t result_flags;
    uint32_t result_memory;
} instruction_case;

static void instruction_families(gs_machine *machine)
{
    static const instruction_case cases[] = {
        /* ADC A,W and SBC A,W consume carry. */
        {{0xc8, 0x91}, 2, {0x01ff}, 0x01, 0, {0x0101}, 0x11, 0},
        {{0xc8, 0xb1}, 2, {0x0100}, 0x01, 0, {0x01fe}, 0x93, 0},
        /* ADC BC,# and SBC XDE,# at word and long width. */
        {{0xd9, 0xc9, 0xff, 0x7f}, 4, {0, 0}, 0x01, 0, {0, 0x8000}, 0x94, 0},
        {{0xea, 0xcb, 1, 0, 0, 0}, 6, {0, 0, 0}, 0x01, 0, {0, 0, 0xfffffffe}, 0x83, 0},
        /* RL and RR go through carry; RLC does not. SRA keeps the sign. */
        {{0xc9, 0xea, 0x01}, 3, {0x80}, 0x01, 0, {0x01}, 0x01, 0},
        {{0xc9, 0xeb, 0x01}, 3, {0x01}, 0x00, 0, {0x00}, 0x45, 0},
        {{0xd9, 0xe8, 0x04}, 3, {0, 0x1234}, 0x00, 0, {0, 0x2341}, 0x01, 0},
        {{0xea, 0xfd}, 2, {0x04, 0, 0x80000000}, 0x00, 0, {0x04, 0, 0xf8000000}, 0x80, 0},
        /* Shift count zero means sixteen. */
        {{0xe8, 0xee, 0x00}, 3, {0x00000003}, 0x00, 0, {0x00030000}, 0x04, 0},
        /* MUL, MULS, DIV and DIVS across register widths. */
        {{0xd9, 0x40}, 2, {0xffff0003, 0x0005}, 0, 0, {0x0000000f, 0x0005}, 0, 0},
        {{0xd9, 0x48}, 2, {0x0003, 0xffff}, 0, 0, {0xfffffffd, 0xffff}, 0, 0},
        {{0xcb, 0x50}, 2, {0x0064, 0x07}, 0, 0, {0x020e, 0x07}, 0, 0},
        {{0xcb, 0x58}, 2, {0xff9c, 0x07}, 0, 0, {0xfef2, 0x07}, 0, 0},
        /* Carry-flag bit operations. */
        {{0xc9, 0x23, 0x07}, 3, {0x80}, 0x00, 0, {0x80}, 0x01, 0},
        {{0xc9, 0x20, 0x00}, 3, {0x00}, 0x01, 0, {0x00}, 0x00, 0},
        {{0xd9, 0x29}, 2, {0x0f, 0x8000}, 0x00, 0, {0x0f, 0x8000}, 0x01, 0},
        {{0xc9, 0x34, 0x02}, 3, {0x00}, 0x00, 0, {0x04}, 0x50, 0},
        {{0xc9, 0x32, 0x00}, 3, {0x01}, 0x00, 0, {0x00}, 0x00, 0},
        /* MINC wraps inside an aligned block; MDEC wraps the other way. */
        {{0xd8, 0x38, 0x07, 0x00}, 4, {0x0107}, 0, 0, {0x0100}, 0, 0},
        {{0xd8, 0x3d, 0x06, 0x00}, 4, {0x0100}, 0, 0, {0x0106}, 0, 0},
        /* MIRR, BS1F, BS1B and PAA. */
        {{0xd9, 0x16}, 2, {0, 0x0001}, 0, 0, {0, 0x8000}, 0, 0},
        {{0xd9, 0x0e}, 2, {0, 0x0a00}, 0, 0, {0x09, 0x0a00}, 0, 0},
        {{0xd9, 0x0f}, 2, {0, 0x0a00}, 0, 0, {0x0b, 0x0a00}, 0, 0},
        {{0xd9, 0x14}, 2, {0, 0x1233}, 0, 0, {0, 0x1234}, 0, 0},
        /* EX XWA with memory is not defined; EX (XHL),BC is. */
        {{0x93, 0x31}, 2, {0, 0x1111, 0, 0x4800}, 0, 0x2222, {0, 0x2222, 0, 0x4800}, 0, 0x1111},
        /* Memory forms: SBC, ADC to memory, rotate, DIV. */
        {{0x83, 0xb1}, 2, {0x10, 0, 0, 0x4800}, 0x01, 0x05, {0x0a, 0, 0, 0x4800}, 0x12, 0x05},
        {{0x83, 0x39, 0x01}, 3, {0, 0, 0, 0x4800}, 0x01, 0x7f, {0, 0, 0, 0x4800}, 0x94, 0x81},
        {{0x83, 0x7d}, 2, {0, 0, 0, 0x4800}, 0x00, 0x81, {0, 0, 0, 0x4800}, 0x85, 0xc0},
        {{0x93, 0x50}, 2, {100, 0, 0, 0x4800}, 0x00, 7, {0x0002000e, 0, 0, 0x4800}, 0x00, 7},
        /* RLD and RRD rotate digits between A and memory. */
        {{0x83, 0x06}, 2, {0x12, 0, 0, 0x4800}, 0, 0x34, {0x13, 0, 0, 0x4800}, 0x00, 0x42},
        {{0x83, 0x07}, 2, {0x12, 0, 0, 0x4800}, 0, 0x34, {0x14, 0, 0, 0x4800}, 0x04, 0x23},
        /* Destination forms: carry ops, TSET and POP to memory. */
        {{0xb3, 0x9f}, 2, {0, 0, 0, 0x4800}, 0x00, 0x80, {0, 0, 0, 0x4800}, 0x01, 0x80},
        {{0xb3, 0xa0}, 2, {0, 0, 0, 0x4800}, 0x01, 0x00, {0, 0, 0, 0x4800}, 0x01, 0x01},
        {{0xb3, 0x2c}, 2, {0x03, 0, 0, 0x4800}, 0x01, 0x00, {0x03, 0, 0, 0x4800}, 0x01, 0x08},
        {{0xb3, 0xaa}, 2, {0, 0, 0, 0x4800}, 0x00, 0x00, {0, 0, 0, 0x4800}, 0x50, 0x04},
        /* MULA adds signed (XDE) * (XHL) and steps XHL back a word. */
        {{0xd9, 0x19}, 2, {0, 1, 0x4800, 0x4800}, 0, 0xfffd, {0, 10, 0x4800, 0x47fe}, 0, 0xfffd},
        /* One-byte flag instructions. */
        {{0x12}, 1, {0}, 0x01, 0, {0}, 0x00, 0},
        {{0x12}, 1, {0}, 0x02, 0, {0}, 0x01, 0},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const instruction_case *test = &cases[i];
        CHECK(gs_reset(machine) == GS_OK);
        memcpy(machine->run.ram, test->code, test->length);
        for (unsigned byte = 0; byte < 4; ++byte)
            machine->run.ram[0x800 + byte] = (uint8_t)(test->memory >> (8 * byte));
        gs_main_cpu *cpu = &machine->run.main;
        cpu->pc = 0x4000;
        cpu->sp = 0x6000;
        cpu->sr = 0xf800 | test->flags;
        memcpy(cpu->bank[0], test->before, sizeof(test->before));
        gs_main_step(machine);
        uint32_t memory = 0;
        for (unsigned byte = 0; byte < 4; ++byte)
            memory |= (uint32_t)machine->run.ram[0x800 + byte] << (8 * byte);
        if (machine->run.fault.cpu != GS_CPU_NONE || cpu->pc != 0x4000u + test->length ||
            memcmp(cpu->bank[0], test->after, sizeof(test->after)) != 0 ||
            (cpu->sr & 0xff) != test->result_flags || memory != test->result_memory) {
            fprintf(stderr, "case %u: xwa=%08" PRIx32 " xbc=%08" PRIx32 " xde=%08" PRIx32
                    " flags=%02x memory=%08" PRIx32 " fault=%d\n", i, cpu->bank[0][0],
                    cpu->bank[0][1], cpu->bank[0][2], cpu->sr & 0xff, memory,
                    machine->run.fault.cpu);
            exit(1);
        }
    }
}

static void control_instructions(gs_machine *machine)
{
    static const uint8_t program[] = {
        0xee, 0x0c, 0xfc, 0xff, /* LINK XIZ,-4 */
        0xee, 0x0d,             /* UNLK XIZ */
        0x0c,                   /* INCF */
        0x0d,                   /* DECF */
        0xe8, 0x2e, 0x04,       /* LDC DMAS1,XWA */
        0xe9, 0x2f, 0x04,       /* LDC XBC,DMAS1 */
        0x18, 0x16, 0x19,       /* PUSH F; EX F,F'; POP F */
        0xf3, 0x13, 0x10, 0x00, 0x33, /* LDAR XHL,$+4+16 */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram, program, sizeof(program));
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sp = 0x6000;
    cpu->sr = 0xf8c1;
    cpu->index[2] = UINT32_C(0x00005555);
    cpu->bank[0][0] = UINT32_C(0x00204000);
#define STEP() do { machine->run.now = cpu->next; gs_main_step(machine); \
                    CHECK(machine->run.fault.cpu == GS_CPU_NONE); } while (0)
    STEP();
    CHECK(cpu->index[2] == 0x5ffc && cpu->sp == 0x5ff8);
    STEP();
    CHECK(cpu->index[2] == 0x5555 && cpu->sp == 0x6000);
    STEP();
    CHECK(cpu->sr == 0xf9c1);
    STEP();
    CHECK(cpu->sr == 0xf8c1);
    STEP();
    STEP();
    CHECK(cpu->dma_source[1] == 0x204000 && cpu->bank[0][1] == 0x204000);
    STEP();
    STEP();
    CHECK((cpu->sr & 0xff) == 0 && cpu->alternate_flags == 0xc1);
    STEP();
    CHECK((cpu->sr & 0xff) == 0xc1 && cpu->sp == 0x6000);
    STEP();
    CHECK(cpu->bank[0][3] == cpu->pc - 1 + 16);
    static const uint8_t absolute[] = {
        0x09, 0x5a,                         /* PUSH 5Ah */
        0xf7, 0x00, 0x80, 0x00, 0x77, 0x00, /* LDX (80h),77h */
        0x1c, 0x10, 0x40,                   /* CALL 4010h */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram, absolute, sizeof(absolute));
    memcpy(machine->run.ram + 0x10, "\x1a\x30\x40", 3); /* JP 4030h */
    cpu->pc = 0x4000;
    cpu->sp = 0x6000;
    STEP();
    CHECK(cpu->sp == 0x5fff && machine->run.ram[0x1fff] == 0x5a);
    STEP();
    CHECK(machine->run.io[0x80] == 0x77 && cpu->pc == 0x4008);
    STEP();
    CHECK(cpu->pc == 0x4010 && cpu->sp == 0x5ffb);
    CHECK(machine->run.ram[0x1ffb] == 0x0b && machine->run.ram[0x1ffc] == 0x40);
    STEP();
    CHECK(cpu->pc == 0x4030);
#undef STEP
}

/* Every cell of the four instruction code maps in the TLCS-900 data book.
   A cell the manual defines must execute; a blank one must fault. */
static bool decodes(gs_machine *machine, const uint8_t *code, size_t length)
{
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram, code, length);
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = 0x4000;
    cpu->sp = 0x6000;
    cpu->sr = 0xf800;
    for (unsigned i = 0; i < 4; ++i)
        cpu->bank[0][i] = 0x4800;
    gs_main_step(machine);
    return machine->run.fault.cpu == GS_CPU_NONE;
}

static void code_map_coverage(gs_machine *machine)
{
    enum { B = 1, W = 2, L = 4 };
    static const struct { uint8_t first, last, sizes; } registers[] = {
        {0x03, 0x05, B | W | L}, {0x06, 0x0b, B | W}, {0x0c, 0x0d, L}, {0x0e, 0x0f, W},
        {0x10, 0x10, B}, {0x12, 0x13, W | L}, {0x14, 0x14, W | L}, {0x16, 0x16, W},
        {0x19, 0x19, W}, {0x1c, 0x1c, B | W}, {0x20, 0x24, B | W}, {0x28, 0x2c, B | W},
        {0x2e, 0x2f, B | W | L}, {0x30, 0x34, B | W}, {0x38, 0x3a, W}, {0x3c, 0x3e, W},
        {0x40, 0x5f, B | W}, {0x60, 0x6f, B | W | L}, {0x70, 0x7f, B | W},
        {0x80, 0xaf, B | W | L}, {0xb0, 0xb7, B | W | L}, {0xb8, 0xbf, B | W},
        {0xc0, 0xd7, B | W | L}, {0xd8, 0xdf, B | W}, {0xe0, 0xff, B | W | L}
    }, sources[] = {
        {0x04, 0x04, B | W}, {0x06, 0x07, B}, {0x10, 0x17, B | W}, {0x19, 0x19, B | W},
        {0x20, 0x27, B | W | L}, {0x30, 0x6f, B | W}, {0x78, 0x7f, B | W},
        {0x80, 0xff, B | W | L}
    };
    for (unsigned size = 0; size < 3; ++size) {
        for (unsigned sub = 0; sub < 256; ++sub) {
            bool defined = false;
            for (unsigned i = 0; i < sizeof(registers) / sizeof(registers[0]); ++i)
                defined |= sub >= registers[i].first && sub <= registers[i].last &&
                           (registers[i].sizes & (1u << size));
            /* LDC takes a control register number as its operand byte. */
            uint8_t code[8] = {(uint8_t)(0xc9 + 0x10 * size), (uint8_t)sub,
                               (uint8_t)(size == 0 ? 0x22 : size == 1 ? 0x20 : 0x00), 0, 0, 0};
            if (sub >= 0x38 && sub <= 0x3e)
                code[2] = 4; /* a power-of-two modulus less its step */
            if (decodes(machine, code, sizeof(code)) != defined) {
                fprintf(stderr, "register size %u sub %02x defined %d\n", size, sub, defined);
                exit(1);
            }

            defined = false;
            for (unsigned i = 0; i < sizeof(sources) / sizeof(sources[0]); ++i)
                defined |= sub >= sources[i].first && sub <= sources[i].last &&
                           (sources[i].sizes & (1u << size));
            /* LDI and LDD forms require the XHL or XIY source. */
            unsigned base = sub >= 0x10 && sub <= 0x13 ? 3 : 1;
            uint8_t memory[8] = {(uint8_t)(0x80 + 0x10 * size + base), (uint8_t)sub, 0, 0x48};
            if (decodes(machine, memory, sizeof(memory)) != defined) {
                fprintf(stderr, "source size %u sub %02x defined %d\n", size, sub, defined);
                exit(1);
            }
        }
    }
    for (unsigned sub = 0; sub < 256; ++sub) {
        bool defined = sub == 0x00 || sub == 0x02 || sub == 0x04 || sub == 0x06 ||
                       sub == 0x14 || sub == 0x16 || (sub >= 0x20 && sub <= 0x2c) ||
                       (sub >= 0x30 && sub <= 0x37) || (sub >= 0x40 && sub <= 0x47) ||
                       (sub >= 0x50 && sub <= 0x57) || (sub >= 0x60 && sub <= 0x67) ||
                       sub >= 0x80;
        uint8_t code[8] = {0xb1, (uint8_t)sub, 0, 0x48};
        if (decodes(machine, code, sizeof(code)) != defined) {
            fprintf(stderr, "destination sub %02x defined %d\n", sub, defined);
            exit(1);
        }
    }
    /* One-byte map. 01 and 04 belong to the original 900 CPU's mode switches. */
    for (unsigned opcode = 0; opcode < 0x80; ++opcode) {
        bool defined = opcode != 0x01 && opcode != 0x04 && opcode != 0x1f &&
                       !(opcode >= 0x50 && opcode < 0x58);
        uint8_t code[8] = {(uint8_t)opcode, 0, 0x48};
        if (decodes(machine, code, sizeof(code)) != defined) {
            fprintf(stderr, "opcode %02x defined %d\n", opcode, defined);
            exit(1);
        }
    }
}

/* Sound drivers in commercial carts stopped on SCF and on IY loads; keep those
   and one case from each prefixed group. */
static void sound_cpu_groups(gs_machine *machine)
{
    static const uint8_t program[] = {
        0x37,                   /* SCF */
        0x3f,                   /* CCF */
        0xfd, 0x21, 0x00, 0x01, /* LD IY,0100h */
        0xfd, 0x36, 0x02, 0x81, /* LD (IY+2),81h */
        0xfd, 0xcb, 0x02, 0x06, /* RLC (IY+2) */
        0xfd, 0x46, 0x02,       /* LD B,(IY+2) */
        0x21, 0x05, 0x01,       /* LD HL,0105h */
        0x11, 0x09, 0x01,       /* LD DE,0109h */
        0x01, 0x04, 0x00,       /* LD BC,4 */
        0xed, 0xb8,             /* LDDR */
        0x76,                   /* HALT */
    };
    CHECK(gs_reset(machine) == GS_OK);
    memcpy(machine->run.ram + 0x3000, program, sizeof(program));
    memcpy(machine->run.ram + 0x3102, "\1\2\3\4", 4);
    gs_sound_cpu *cpu = &machine->run.sound;
    cpu->enabled = true;
    cpu->sp = 0x1000;
    for (unsigned i = 0; i < 64 && !cpu->halted; ++i) {
        machine->run.now = cpu->next;
        gs_sound_step(machine);
        if (i == 0)
            CHECK(cpu->flags & 1);
        if (i == 1)
            CHECK(!(cpu->flags & 1));
        CHECK(machine->run.fault.cpu == GS_CPU_NONE);
    }
    CHECK(cpu->halted && cpu->iy == 0x100);
    CHECK(cpu->gpr[0] == 0 && cpu->gpr[1] == 0); /* BC counted down. */
    CHECK(cpu->gpr[4] == 0x01 && cpu->gpr[5] == 0x01); /* HL walked backwards. */
    CHECK(machine->run.ram[0x3106] == 0x03 && machine->run.ram[0x3109] == 0x04);
}

/* Count rising edges and the peak over whole frames of generated audio. */
static void listen(gs_machine *machine, unsigned samples, unsigned side,
                   unsigned *rises, int *peak)
{
    int16_t previous = 0, stereo[2];
    *rises = 0;
    *peak = 0;
    for (unsigned i = 0; i < samples; ++i) {
        for (unsigned step = 0; step < 4; ++step)
            gs_psg_step(machine);
        gs_audio_sample(machine, stereo);
        if (previous <= 0 && stereo[side] > 0)
            ++*rises;
        previous = stereo[side];
        int size = stereo[side] < 0 ? -stereo[side] : stereo[side];
        if (size > *peak)
            *peak = size;
    }
}

static void tone_period(gs_machine *machine, unsigned voice, unsigned period)
{
    gs_psg_write(machine, 0, (uint8_t)(0x80 | voice << 5 | (period & 15)));
    gs_psg_write(machine, 0, (uint8_t)(period >> 4));
}

static void sound_chip(gs_machine *machine)
{
    unsigned rises;
    int peak;
    /* Each voice sounds at 3.072 MHz / (32 * period): period 96 is 1 kHz. */
    for (unsigned voice = 0; voice < 3; ++voice) {
        for (unsigned side = 0; side < 2; ++side) {
            CHECK(gs_reset(machine) == GS_OK);
            machine->run.io[0xb8] = 0x55;
            tone_period(machine, voice, 96);
            gs_psg_write(machine, side, (uint8_t)(0x90 | voice << 5));
            listen(machine, GS_AUDIO_RATE, side, &rises, &peak);
            CHECK(rises >= 999 && rises <= 1001 && peak == 2048);
            listen(machine, 4800, side ^ 1u, &rises, &peak);
            CHECK(peak == 0);
        }
    }
    /* Three voices add; attenuation steps down and 15 is silent. */
    CHECK(gs_reset(machine) == GS_OK);
    machine->run.io[0xb8] = 0x55;
    for (unsigned voice = 0; voice < 3; ++voice) {
        tone_period(machine, voice, 96);
        gs_psg_write(machine, 0, (uint8_t)(0x90 | voice << 5));
    }
    listen(machine, 4800, 0, &rises, &peak);
    CHECK(peak == 3 * 2048);
    gs_psg_write(machine, 0, 0x9f);
    gs_psg_write(machine, 0, 0xbf);
    gs_psg_write(machine, 0, 0xd1);
    listen(machine, 4800, 0, &rises, &peak);
    CHECK(peak == 1627);
    /* Rewriting a period does not restart the wave. */
    tone_period(machine, 2, 96);
    gs_psg_write(machine, 0, 0xd0);
    unsigned total = 0;
    for (unsigned i = 0; i < 1000; ++i) {
        tone_period(machine, 2, 96);
        listen(machine, 48, 0, &rises, &peak);
        total += rises;
    }
    CHECK(total >= 990 && total <= 1010);
    /* White and periodic noise differ, and follow the right port's period. */
    static const uint8_t noise[] = {0xe0, 0xe4};
    unsigned edges[2];
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(gs_reset(machine) == GS_OK);
        machine->run.io[0xb8] = 0x55;
        gs_psg_write(machine, 0, 0xf0);
        gs_psg_write(machine, 1, noise[i]);
        listen(machine, GS_AUDIO_RATE, 0, &edges[i], &peak);
        CHECK(peak == 2048);
    }
    CHECK(edges[0] >= 398 && edges[0] <= 402); /* 6 kHz shifts, 15-bit loop. */
    CHECK(edges[1] > 600);
    /* The DAC is heard on its own side, and a held level fades out. */
    CHECK(gs_reset(machine) == GS_OK);
    machine->run.io[0xb8] = 0x55;
    int16_t stereo[2];
    gs_bus_write(machine, 0xa2, 0xff);
    gs_audio_sample(machine, stereo);
    CHECK(stereo[0] == 255 * 83 && stereo[1] == 0);
    for (unsigned i = 0; i < GS_AUDIO_RATE; ++i)
        gs_audio_sample(machine, stereo);
    CHECK(stereo[0] >= 0 && stereo[0] < 400);
    gs_bus_write(machine, 0xa3, 0x80);
    gs_audio_sample(machine, stereo);
    CHECK(stereo[1] == 128 * 83);
}

/* A console saved while off resumes in another machine; anything else is
   refused without touching the session. */
static void console_state(gs_machine *machine)
{
    static uint8_t state[GS_CONSOLE_BYTES], again[GS_CONSOLE_BYTES];
    CHECK(gs_reset(machine) == GS_OK);
    CHECK(!gs_is_powered_off(machine));
    CHECK(gs_console_save(machine, state, sizeof(state)) == GS_STILL_POWERED);
    gs_main_cpu *cpu = &machine->run.main;
    cpu->halted = true;
    cpu->pc = 0xff1128;
    cpu->sp = 0x6c00;
    cpu->sr = 0xdb91;
    cpu->alternate_flags = 0x5a;
    cpu->bank[3][2] = UINT32_C(0x89abcdef);
    cpu->dma_mode[3] = 0x10;
    machine->run.ram[0x2f87] = 1;
    machine->run.ram[0x3fff] = 0x77;
    machine->run.io[0xb8] = machine->run.io[0xb9] = 0xaa;
    CHECK(gs_is_powered_off(machine));
    CHECK(gs_console_save(machine, state, sizeof(state) - 1) == GS_INVALID_ARGUMENT);
    CHECK(gs_console_save(machine, state, sizeof(state)) == GS_OK);

    CHECK(gs_reset(machine) == GS_OK);
    for (unsigned bad = 0; bad < 4; ++bad) {
        memcpy(again, state, sizeof(state));
        if (bad == 0)
            again[0] ^= 1;
        else if (bad == 1)
            again[4] = GS_CONSOLE_VERSION + 1;
        else if (bad == 2)
            again[8 + 0x4000 + 0xb8] = 0x55; /* not standby */
        uint32_t pc = cpu->pc;
        CHECK(gs_console_restore(machine, again, sizeof(again) - (bad == 3)) ==
              GS_BAD_CONSOLE_STATE);
        CHECK(cpu->pc == pc && machine->run.ram[0x3fff] == 0 && !cpu->halted);
    }
    CHECK(gs_console_restore(machine, state, sizeof(state)) == GS_OK);
    CHECK(cpu->halted && cpu->pc == 0xff1128 && cpu->sp == 0x6c00 && cpu->sr == 0xdb91);
    CHECK(cpu->alternate_flags == 0x5a && cpu->bank[3][2] == UINT32_C(0x89abcdef));
    CHECK(cpu->dma_mode[3] == 0x10 && machine->run.ram[0x3fff] == 0x77);
    CHECK(gs_console_save(machine, again, sizeof(again)) == GS_OK);
    CHECK(memcmp(state, again, sizeof(state)) == 0);
    /* The settings sum follows the language, carry and borrow included. */
    machine->run.ram[0x2c14] = 0x00;
    machine->run.ram[0x2c15] = 0x01;
    CHECK(gs_set_language(machine, GS_LANGUAGE_JAPANESE) == GS_OK);
    CHECK(machine->run.ram[0x2f87] == 0);
    CHECK(machine->run.ram[0x2c14] == 0xff && machine->run.ram[0x2c15] == 0x00);
    CHECK(gs_set_language(machine, GS_LANGUAGE_JAPANESE) == GS_OK);
    CHECK(machine->run.ram[0x2c14] == 0xff && machine->run.ram[0x2c15] == 0x00);
    CHECK(gs_set_language(machine, GS_LANGUAGE_ENGLISH) == GS_OK);
    CHECK(machine->run.ram[0x2c14] == 0x00 && machine->run.ram[0x2c15] == 0x01);
    CHECK(gs_set_language(machine, GS_LANGUAGE_JAPANESE) == GS_OK);
    CHECK(gs_set_language(machine, (gs_language)2) == GS_INVALID_ARGUMENT);
}

static void power_off_moves_a_stack_out_of_the_firmware_tables(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    machine->run.main.sp = 0x6010;
    machine->run.ram[0x2010] = 0xab;
    CHECK(gs_power_off(machine) != GS_OK); /* no firmware to obey */
    CHECK(machine->run.ram[0x1f00] == 0xab);
}

/* Timer 0 on its external input counts H-blank pulses, which is how games
   split the screen. There is one per line 0 to 150 and one before line 0. */
static void hblank_clocks_timer_zero(gs_machine *machine)
{
    static const struct { uint8_t enable, run; unsigned count; } cases[] = {
        {0x40, 0x81, 152}, {0x00, 0x81, 0}, {0x40, 0x80, 0}, {0x40, 0x01, 152},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        CHECK(gs_reset(machine) == GS_OK);
        machine->run.main.halted = true; /* nothing else touches the registers */
        machine->run.video[0] = cases[i].enable;
        machine->run.io[0x20] = cases[i].run;
        machine->run.io[0x22] = 200;
        gs_frame frame;
        CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
        CHECK(machine->run.timer_count[0] == cases[i].count);
    }
}

/* A micro-DMA channel whose start vector (7Ch-7Fh) names an interrupt takes one
   transfer in place of that interrupt, and clears the vector after its last.
   Games use it to rewrite a palette entry on every H-blank. */
static void micro_dma(gs_machine *machine)
{
    static const uint8_t table[] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    struct { uint8_t vector, mode; unsigned count; unsigned moved; bool irq; } cases[] = {
        {0x10, 0x00, 5, 5, true},  /* timer 0, byte, destination up: five copies of one byte,
                                      then the interrupt is back */
        {0x11, 0x00, 5, 0, true},  /* another vector: the interrupt stays pending */
        {0x00, 0x00, 5, 0, true},  /* no channel started: the interrupt stays pending */
        {0x10, 0x00, 0, 0, false}, /* a zero count is taken and does nothing */
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        CHECK(gs_reset(machine) == GS_OK);
        machine->run.main.halted = true;
        memcpy(machine->run.ram + 0x400, table, sizeof(table));
        memset(machine->run.ram + 0x500, 0, 16);
        machine->run.main.dma_source[2] = 0x4400;
        machine->run.main.dma_dest[2] = 0x4500;
        machine->run.main.dma_count[2] = cases[i].count;
        machine->run.main.dma_mode[2] = cases[i].mode;
        machine->run.io[0x7e] = cases[i].vector;
        machine->run.video[0] = 0x40;
        machine->run.io[0x20] = 0x81;
        machine->run.io[0x22] = 1; /* every H-blank */
        gs_frame frame;
        CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
        for (unsigned k = 0; k < 8; ++k) /* the source holds still in mode 0 */
            CHECK(machine->run.ram[0x500 + k] == (k < cases[i].moved ? table[0] : 0));
        CHECK(((machine->run.io[0x73] & 8u) != 0) == cases[i].irq);
        if (i == 0) {
            CHECK(machine->run.main.dma_count[2] == 0 && machine->run.main.dma_dest[2] == 0x4505);
            CHECK(machine->run.io[0x7e] == 0); /* the last transfer clears the vector */
        } else if (cases[i].vector && cases[i].count) {
            CHECK(machine->run.io[0x7e] == cases[i].vector);
        }
    }
    /* Memory to I/O with a rising source, words: copies the table into palette RAM. */
    CHECK(gs_reset(machine) == GS_OK);
    machine->run.main.halted = true;
    memcpy(machine->run.ram + 0x400, table, sizeof(table));
    machine->run.main.dma_source[0] = 0x4400;
    machine->run.main.dma_dest[0] = 0x8380;
    machine->run.main.dma_count[0] = 2;
    machine->run.main.dma_mode[0] = 0x09; /* mode 2, word */
    machine->run.io[0x7c] = 0x0b;         /* the vertical blank */
    machine->run.video[0] = 0x80;
    gs_frame frame;
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK); /* the short first call ends before vblank */
    CHECK(machine->run.main.dma_count[0] == 2);
    CHECK(gs_run_frame(machine, 0, &frame) == GS_OK);
    CHECK(machine->run.video[0x380] == 0x11 && machine->run.video[0x381] == 0x02); /* high nibble only */
    CHECK(machine->run.main.dma_source[0] == 0x4402 && machine->run.main.dma_count[0] == 1);
    CHECK(!machine->run.irq_pending); /* taken by the channel, not the CPU */
}

static void real_time_clock(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    const uint8_t *io = machine->run.io;
    gs_clock clock = {1999, 1, 1, 0, 0, 0};
    CHECK(gs_set_clock(machine, &clock) == GS_OK);
    static const uint8_t friday[] = {0x99, 0x01, 0x01, 0x00, 0x00, 0x00, 0x35};
    CHECK(memcmp(io + 0x91, friday, sizeof(friday)) == 0);
    /* The last second of a leap February carries into March. */
    clock = (gs_clock){2024, 2, 29, 23, 59, 59};
    CHECK(gs_set_clock(machine, &clock) == GS_OK);
    gs_clock_tick(machine);
    static const uint8_t march[] = {0x24, 0x03, 0x01, 0x00, 0x00, 0x00, 0x05};
    CHECK(memcmp(io + 0x91, march, sizeof(march)) == 0);
    clock = (gs_clock){1999, 12, 31, 23, 59, 59};
    CHECK(gs_set_clock(machine, &clock) == GS_OK);
    gs_clock_tick(machine);
    static const uint8_t millennium[] = {0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x06};
    CHECK(memcmp(io + 0x91, millennium, sizeof(millennium)) == 0);
    static const gs_clock refused[] = {
        {1989, 1, 1, 0, 0, 0}, {2090, 1, 1, 0, 0, 0}, {2023, 2, 29, 0, 0, 0},
        {2023, 13, 1, 0, 0, 0}, {2023, 1, 0, 0, 0, 0}, {2023, 1, 1, 24, 0, 0},
    };
    for (unsigned i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i)
        CHECK(gs_set_clock(machine, &refused[i]) == GS_INVALID_ARGUMENT);
    CHECK(memcmp(io + 0x91, millennium, sizeof(millennium)) == 0);
}

/* Games poll the scanline register to find vblank, which starts at line 152. */
static void raster_line(gs_machine *machine)
{
    CHECK(gs_reset(machine) == GS_OK);
    CHECK(gs_bus_read(machine, 0x8009) == 0);
    uint64_t line = 515;
    machine->run.now = line - 1;
    CHECK(gs_bus_read(machine, 0x8009) == 0);
    machine->run.now = line;
    CHECK(gs_bus_read(machine, 0x8009) == 1);
    machine->run.now = 152 * line;
    CHECK(gs_bus_read(machine, 0x8009) == 0x98);
    gs_bus_write(machine, 0x8009, 7);
    CHECK(gs_bus_read(machine, 0x8009) == 0x98);
    machine->run.now = GS_FRAME_TICKS - 1;
    CHECK(gs_bus_read(machine, 0x8009) == 198);
    machine->run.now = GS_FRAME_TICKS;
    CHECK(gs_bus_read(machine, 0x8009) == 0);
}

static void large_cartridges(gs_machine *machine)
{
    uint8_t firmware[GS_FIRMWARE_BYTES] = {[0xff02] = 0xff};
    uint8_t *cart = malloc(GS_CART_32MBIT_BYTES);
    CHECK(cart);
    for (size_t i = 0; i < GS_CART_32MBIT_BYTES; ++i)
        cart[i] = (uint8_t)(i >> 13 | 1);
    memset(cart + 0x1c, 0, 4);
    cart[0x1c] = 0x40;
    cart[0x1e] = 0x20;
    cart[0x23] = 0x10;
    CHECK(gs_load_color(machine, firmware, sizeof(firmware), cart,
                        3 * GS_CART_8MBIT_BYTES) == GS_UNSUPPORTED_GEOMETRY);
    static const size_t sizes[] = {GS_CART_16MBIT_BYTES, GS_CART_32MBIT_BYTES};
    for (unsigned n = 0; n < 2; ++n) {
        CHECK(gs_load_color(machine, firmware, sizeof(firmware), cart, sizes[n]) == GS_OK);
        CHECK(gs_bus_read(machine, 0x3f0000) == cart[0x1f0000]);
        CHECK(gs_bus_read(machine, 0x800000) == (n ? cart[0x200000] : 0xff));
        CHECK(gs_bus_read(machine, 0x9fffff) == (n ? cart[0x3fffff] : 0xff));
        uint32_t chip = n ? 0x800000 : 0x200000;
        size_t start = n ? GS_CART_16MBIT_BYTES : 0;
        gs_bus_write(machine, chip + 0x5555, 0xaa);
        gs_bus_write(machine, chip + 0x2aaa, 0x55);
        gs_bus_write(machine, chip + 0x5555, 0x90);
        CHECK(gs_bus_read(machine, chip) == 0x98 && gs_bus_read(machine, chip + 1) == 0x2f);
        if (n) /* The first chip stays in read mode. */
            CHECK(gs_bus_read(machine, 0x200001) == cart[1]);
        gs_bus_write(machine, chip, 0xf0);
        static const uint8_t erase[][2] = {{0, 0xaa}, {1, 0x55}, {0, 0x80}, {0, 0xaa}, {1, 0x55}};
        for (unsigned i = 0; i < 5; ++i)
            gs_bus_write(machine, chip + (erase[i][0] ? 0x2aaa : 0x5555), erase[i][1]);
        gs_bus_write(machine, chip + 0x1fa000, 0x30);
        CHECK(gs_bus_read(machine, chip + 0x1fa000) == 0xff);
        CHECK(gs_bus_read(machine, chip + 0x1fc000) == cart[start + 0x1fc000]);
        CHECK(gs_flash_changed(machine));
        size_t bytes = 0;
        const uint8_t *image = gs_flash_image(machine, &bytes);
        CHECK(bytes == sizes[n] && image[start + 0x1fbfff] == 0xff);
    }
    free(cart);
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
    CHECK(frame.ticks == 78280);
    startup_cpu(machine);
    decimal_adjust(machine);
    byte_set_condition(machine);
    word_register_and(machine);
    boot_arithmetic(machine);
    software_interrupt(machine);
    gameplay_arithmetic(machine);
    sound_indexed_operands(machine);
    block_cpu(machine);
    instruction_families(machine);
    control_instructions(machine);
    code_map_coverage(machine);
    large_cartridges(machine);
    raster_line(machine);
    sound_cpu_groups(machine);
    sound_chip(machine);
    console_state(machine);
    real_time_clock(machine);
    hblank_clocks_timer_zero(machine);
    micro_dma(machine);
    power_off_moves_a_stack_out_of_the_firmware_tables(machine);
    color_compatibility_palette(machine);
    power_and_battery(machine);
    sound_load_word(machine);
    main_timers(machine);
    sample_timer_ends_a_wait(machine);
    upper_main_timers(machine);
    sound_timer(machine);
    sound_nmi(machine);
    free(cart);
    cart = read_cart(argv[2], GS_CART_BYTES + 1, &size);
    CHECK(cart);
    flash(machine, cart, size);
    printf("native: digest=%016" PRIx64 "\n", first);
    free(cart);
    gs_destroy(machine);
    return 0;
}
