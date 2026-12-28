#include "pocket.h"

#include <stdlib.h>
#include <string.h>

_Static_assert(GS_FRAME_TICKS == LINE_TICKS * LINES, "frame clock");

_Static_assert(GS_MAX_AUDIO_FRAMES == (GS_FRAME_TICKS + SAMPLE_TICKS - 1) / SAMPLE_TICKS,
               "audio bound");

/* A call to gs_run_frame ends just after the last visible line is drawn, so a
   button pressed during a call reaches the game's vblank read in that same
   call. The machine itself still starts at the top of the first line, which
   makes the first call shorter than the rest. */
static unsigned frame_phase(uint64_t now)
{
    return (unsigned)(now % GS_FRAME_TICKS);
}

static const uint8_t diagnostic_firmware[GS_FIRMWARE_BYTES] = {
    /* JP 0x200040; the rest of this authored stub is the vector table. */
    [0] = 0x1b, [1] = 0x40, [2] = 0x00, [3] = 0x20,
    [0xff02] = 0xff,
    [0xff2c] = 0x00, [0xff2d] = 0x02, [0xff2e] = 0x20
};

gs_machine *gs_create(void)
{
    return calloc(1, sizeof(gs_machine));
}

void gs_destroy(gs_machine *machine)
{
    free(machine);
}

uint8_t *gs_machine_ram(gs_machine *machine, size_t *bytes)
{
    if (!machine)
        return NULL;
    if (bytes)
        *bytes = sizeof(machine->run.ram);
    return machine->run.ram;
}

static const uint8_t diagnostic_signature[] = {'G', 'S', 'D', 'I', 1};
static const uint8_t original_firmware_signature[] = {'G', 'S', 'K', '1', 1};
enum { COLOR_DIAGNOSTIC = 1, ORIGINAL_DIAGNOSTIC = 2 };

static gs_status load(gs_machine *machine, const uint8_t *firmware, const uint8_t *cart,
                      size_t bytes, bool original_pocket)
{
    memcpy(machine->firmware, firmware, GS_FIRMWARE_BYTES);
    memcpy(machine->cart, cart, bytes);
    machine->cart_bytes = bytes;
    machine->original_pocket = original_pocket;
    machine->flash_changed = false;
    machine->identity = gs_state_identity(machine);
    return gs_reset(machine);
}

static gs_status check_diagnostic(const uint8_t *image, size_t bytes, unsigned profile)
{
    size_t header = sizeof(diagnostic_signature);
    if (bytes < header + 2)
        return GS_TRUNCATED_CART;
    if (memcmp(image, diagnostic_signature, header) != 0)
        return GS_MALFORMED_CART;
    if (image[header] != profile)
        return GS_WRONG_PROFILE;
    if (image[header + 1] != 1 || bytes > GS_CART_BYTES)
        return GS_UNSUPPORTED_GEOMETRY;
    if (bytes < GS_CART_BYTES)
        return GS_TRUNCATED_CART;
    return GS_OK;
}

gs_status gs_load_diagnostic(gs_machine *machine, const void *cart, size_t bytes)
{
    if (!machine || !cart)
        return GS_INVALID_ARGUMENT;
    gs_status status = check_diagnostic(cart, bytes, COLOR_DIAGNOSTIC);
    return status == GS_OK ? load(machine, diagnostic_firmware, cart, bytes, false) : status;
}

static bool authored_original_firmware(const uint8_t *firmware)
{
    return memcmp(firmware, original_firmware_signature, sizeof(original_firmware_signature)) == 0;
}

static bool valid_firmware_vector(const uint8_t *firmware)
{
    return firmware[0xff02] == 0xff && firmware[0xff01] < 0xff;
}

gs_status gs_load_original_diagnostic(gs_machine *machine, const void *firmware,
                                      size_t firmware_bytes, const void *cart, size_t cart_bytes)
{
    const uint8_t *rom = firmware;
    if (!machine || !cart)
        return GS_INVALID_ARGUMENT;
    if (!rom || !firmware_bytes)
        return GS_NO_FIRMWARE;
    if (firmware_bytes != GS_FIRMWARE_BYTES || !valid_firmware_vector(rom))
        return GS_MALFORMED_FIRMWARE;
    if (!authored_original_firmware(rom))
        return GS_WRONG_PROFILE;
    gs_status status = check_diagnostic(cart, cart_bytes, ORIGINAL_DIAGNOSTIC);
    return status == GS_OK ? load(machine, rom, cart, cart_bytes, true) : status;
}

gs_status gs_load_color(gs_machine *machine, const void *firmware, size_t firmware_bytes,
                        const void *cart, size_t cart_bytes)
{
    const uint8_t *rom = firmware;
    const uint8_t *image = cart;
    if (!machine || !image)
        return GS_INVALID_ARGUMENT;
    if (!rom || !firmware_bytes)
        return GS_NO_FIRMWARE;
    if (firmware_bytes != GS_FIRMWARE_BYTES || !valid_firmware_vector(rom))
        return GS_MALFORMED_FIRMWARE;
    if (authored_original_firmware(rom))
        return GS_WRONG_PROFILE;
    if (cart_bytes < GS_CART_BYTES)
        return GS_TRUNCATED_CART;
    if (cart_bytes != GS_CART_BYTES && cart_bytes != GS_CART_8MBIT_BYTES &&
        cart_bytes != GS_CART_16MBIT_BYTES && cart_bytes != GS_CART_32MBIT_BYTES)
        return GS_UNSUPPORTED_GEOMETRY;
    if (memcmp(image, diagnostic_signature, sizeof(diagnostic_signature)) == 0 &&
        image[sizeof(diagnostic_signature)] == ORIGINAL_DIAGNOSTIC)
        return GS_WRONG_PROFILE;

    uint32_t entry = image[0x1c] | (uint32_t)image[0x1d] << 8 |
                     (uint32_t)image[0x1e] << 16 | (uint32_t)image[0x1f] << 24;
    if (entry < CART_BASE + 0x40 || entry >= CART_BASE + (cart_bytes < GS_CART_16MBIT_BYTES ?
                                                        cart_bytes : GS_CART_16MBIT_BYTES))
        return GS_MALFORMED_CART;
    /* 10h is a Color cartridge. 00h is a monochrome one, which the Color
       firmware runs in the video chip's compatibility mode. */
    if (image[0x23] != 0x10 && image[0x23] != 0x00)
        return GS_MALFORMED_CART;
    return load(machine, rom, image, cart_bytes, false);
}

gs_status gs_reset(gs_machine *machine)
{
    if (!machine)
        return GS_INVALID_ARGUMENT;
    if (!machine->cart_bytes)
        return GS_NO_CART;
    memset(&machine->run, 0, sizeof(machine->run));
    memset(machine->flash_state, 0, sizeof(machine->flash_state));
    machine->run.main.pc = gs_bus_read(machine, 0xffff00) |
                           (uint32_t)gs_bus_read(machine, 0xffff01) << 8 |
                           (uint32_t)gs_bus_read(machine, 0xffff02) << 16;
    machine->run.main.sp = 0x100;
    machine->run.main.sr = 0xf800;
    machine->run.trace.reset_pc = machine->run.main.pc;
    gs_video_reset(machine);
    gs_psg_reset(machine);
    return GS_OK;
}

/* The first chip sits at 0x200000; a second one, if fitted, at 0x800000. */
bool gs_cart_offset(const gs_machine *machine, uint32_t address, size_t *offset)
{
    size_t first = machine->cart_bytes < GS_CART_16MBIT_BYTES ?
        machine->cart_bytes : GS_CART_16MBIT_BYTES;
    if (address >= CART_BASE && address - CART_BASE < first) {
        *offset = address - CART_BASE;
        return true;
    }
    if (address >= CART_HIGH_BASE && address - CART_HIGH_BASE < machine->cart_bytes - first) {
        *offset = first + (address - CART_HIGH_BASE);
        return true;
    }
    return false;
}

uint8_t gs_bus_read(gs_machine *machine, uint32_t address)
{
    address &= 0xffffff;
    if (address == 0xb0)
        return (uint8_t)(machine->run.buttons & (GS_POWER - 1));
    if (address == 0xb1)
        return (uint8_t)(2u | ((machine->run.buttons & GS_POWER) != 0));
    if (address >= 0x60 && address < 0x68) {
        machine->run.io[0x6d] &= (uint8_t)~0x80; /* Clear end of conversion. */
        unsigned value = machine->run.adc_result[(address - 0x60) / 2];
        if (address & 1u) {
            machine->run.io[0x70] &= (uint8_t)~0x80; /* Acknowledge INTAD. */
            return (uint8_t)(value >> 2);
        }
        return (uint8_t)((value << 6) | 0x3f);
    }
    if (address < sizeof(machine->run.io))
        return machine->run.io[address];
    if (address >= 0x4000 && address < 0x8000)
        return machine->run.ram[address - 0x4000];
    if (address == 0x8009) /* The line the K2GE is scanning, vblank included. */
        return (uint8_t)(frame_phase(machine->run.now) / LINE_TICKS);
    if (address >= 0x8000 && address < 0xc000)
        return machine->run.video[address - 0x8000];
    size_t offset;
    if (gs_cart_offset(machine, address, &offset))
        return gs_flash_read(machine, offset);
    if (address >= FIRMWARE_BASE)
        return machine->firmware[address - FIRMWARE_BASE];
    return 0xff;
}

static void timer3_output(gs_machine *machine, bool level)
{
    if (level && !machine->run.timer3_output)
        machine->run.sound.irq = true;
    machine->run.timer3_output = level;
}

static uint32_t dma_load(gs_machine *machine, uint32_t address, unsigned size)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 1u << size; ++i)
        value |= (uint32_t)gs_bus_read(machine, address + i) << (8 * i);
    return value;
}

static void dma_store(gs_machine *machine, uint32_t address, unsigned size, uint32_t value)
{
    for (unsigned i = 0; i < 1u << size; ++i)
        gs_bus_write(machine, address + i, (uint8_t)(value >> (8 * i)));
}

/* One micro-DMA transfer replaces the interrupt for a channel whose start
   vector (7Ch-7Fh) names it. A channel with a zero count does nothing; the
   last transfer clears its start vector. Transfers are free of CPU time. */
bool gs_micro_dma(gs_machine *machine, unsigned vector)
{
    gs_main_cpu *cpu = &machine->run.main;
    for (unsigned channel = 0; channel < 4; ++channel) {
        if (machine->run.io[0x7c + channel] != vector)
            continue;
        uint32_t *source = &cpu->dma_source[channel], *dest = &cpu->dma_dest[channel];
        uint32_t *count = &cpu->dma_count[channel];
        unsigned mode = (cpu->dma_mode[channel] >> 2) & 7u, size = cpu->dma_mode[channel] & 3u;
        int32_t step = size < 3 ? 1 << size : 0;
        if (!(*count & 0xffffu))
            return true;
        switch (mode) {
        case 0: case 1: /* I/O to memory, destination steps up or down */
            if (size < 3)
                dma_store(machine, *dest, size, dma_load(machine, *source, size));
            *dest += mode ? -step : step;
            break;
        case 2: case 3: /* memory to I/O, source steps up or down */
            if (size < 3)
                dma_store(machine, *dest, size, dma_load(machine, *source, size));
            *source += mode == 3 ? -step : step;
            break;
        case 4: /* fixed addresses */
            if (size < 3)
                dma_store(machine, *dest, size, dma_load(machine, *source, size));
            break;
        case 5: /* counter mode */
            ++*source;
            break;
        }
        *count = (*count - 1) & 0xffffu;
        if (!*count)
            machine->run.io[0x7c + channel] = 0;
        return true;
    }
    return false;
}

/* One pair of 8-bit timers: 0 and 1, or 2 and 3. A match raises that timer's
   interrupt unless a micro DMA channel takes it. external is the pulse on the
   lower timer's input, which only timer 0 has. Returns whether the upper timer
   matched. */
static bool step_timer_pair(gs_machine *machine, unsigned pair, bool prescaler, bool external)
{
    unsigned run = (machine->run.io[0x20] >> (2 * pair)) & 3u;
    unsigned mode = machine->run.io[0x24 + 4 * pair];
    if (!run || (mode & 0xc0))
        return false;
    static const unsigned divisor[2][4] = {{0, 128, 512, 2048}, {0, 128, 2048, 32768}};
    bool match = false;
    for (unsigned upper = 0; upper < 2; ++upper) {
        unsigned timer = 2 * pair + upper;
        unsigned clock = divisor[upper][(mode >> (2 * upper)) & 3u];
        /* Clock 0 is the external input for the lower timer and the lower
           timer's match for the upper one. */
        bool edge = clock ? prescaler && !(machine->run.timer_prescale & (clock - 1)) :
                    upper ? match : external;
        match = (run & (1u << upper)) && edge &&
            ++machine->run.timer_count[timer] ==
                machine->run.io[0x22 + 4 * pair + upper];
        if (match) {
            machine->run.timer_count[timer] = 0;
            if (!gs_micro_dma(machine, 0x10 + timer))
                machine->run.io[0x73 + pair] |= (uint8_t)(0x08u << (4 * upper));
        }
    }
    return match;
}

/* hblank is the pulse on timer 0's external input, TI0. */
static void step_timers(gs_machine *machine, bool hblank)
{
    bool prescaler = (machine->run.io[0x20] & 0x80) != 0;
    if (prescaler)
        ++machine->run.timer_prescale;
    /* Every internal clock is a multiple of 128 ticks, so between those and
       the H-blank pulses no timer can count. */
    if (!hblank && (!prescaler || (machine->run.timer_prescale & 127u)))
        return;
    step_timer_pair(machine, 0, prescaler, hblank);
    if (step_timer_pair(machine, 1, prescaler, false) && (machine->run.io[0x25] & 0x20))
        timer3_output(machine, !machine->run.timer3_output);
}

static void step_adc(gs_machine *machine)
{
    if (!machine->run.adc_ready || machine->run.now < machine->run.adc_ready)
        return;

    uint8_t mode = machine->run.io[0x6d];
    unsigned last = mode & 3u;
    unsigned first = mode & 0x10 ? 0 : last;
    for (unsigned channel = first; channel <= last; ++channel)
        machine->run.adc_result[channel] = channel == 0 ? 0x3ff : 0;
    machine->run.io[0x70] |= 0x80;
    if (mode & 0x20) {
        machine->run.io[0x6d] = mode | 0x80;
        machine->run.adc_ready = machine->run.now + (mode & 8u ? 320u : 160u);
    } else {
        machine->run.io[0x6d] = (uint8_t)((mode & ~0x40u) | 0x80u);
        machine->run.adc_ready = 0;
    }
}

void gs_bus_write(gs_machine *machine, uint32_t address, uint8_t value)
{
    address &= 0xffffff;
    if (address >= 0x60 && address < 0x68)
        return;
    if (address < sizeof(machine->run.io)) {
        switch (address) {
        case 0x20:
            for (unsigned timer = 0; timer < 4; ++timer)
                if (!(value & (1u << timer)))
                    machine->run.timer_count[timer] = 0;
            break;
        case 0x25:
            switch (value >> 6) {
            case 0: timer3_output(machine, !machine->run.timer3_output); break;
            case 1: timer3_output(machine, true); break;
            case 2: timer3_output(machine, false); break;
            }
            break;
        case 0x6d:
            value = (uint8_t)((machine->run.io[0x6d] & 0xc0) | (value & 0x3f));
            if (value & 4u) {
                value = (uint8_t)((value & ~4u) | 0x40u);
                machine->run.adc_ready = machine->run.now + (value & 8u ? 320u : 160u);
            }
            break;
        case 0x70:
            value &= machine->run.io[0x70] | 0x7f; /* Pending ADC cannot be set by software. */
            break;
        case 0x73: case 0x74:
            value &= machine->run.io[address] | 0x77; /* Zero acknowledges a pending timer IRQ. */
            break;
        case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
            /* The RTC's automatic tick updates these registers directly. */
            machine->run.clock_written |= machine->run.io[address] != value;
            break;
        case 0xa0: case 0xa1:
            /* The main CPU reaches the tone ports while the sound CPU is off. */
            if (!machine->run.sound.enabled && machine->run.io[0xb8] == 0x55)
                gs_psg_write(machine, address == 0xa1 ? 0u : 1u, value);
            break;
        case 0xb8:
            if (value == 0xaa)
                gs_psg_reset(machine);
            break;
        case 0xb9:
            if (value == 0x55) {
                machine->run.sound = (gs_sound_cpu){
                    .sp = 0xffff, .enabled = true, .next = machine->run.now
                };
            } else if (value == 0xaa) {
                machine->run.sound.enabled = false;
            }
            break;
        case 0xba:
            if (machine->run.sound.enabled) {
                machine->run.trace.sound_request_tick = machine->run.now;
                machine->run.sound.nmi = true;
            }
            break;
        }
        machine->run.io[address] = value;
    } else if (address >= 0x4000 && address < 0x8000) {
        machine->run.ram[address - 0x4000] = value;
    } else if (address >= 0x8000 && address < 0xc000) {
        if (address == 0x87e2) {
            if (machine->run.video[0x7f0] != 0xaa)
                return;
            value &= 0x80;
        }
        if (address >= 0x8200 && address < 0x8400 && (address & 1))
            value &= 0x0f;
        machine->run.video[address - 0x8000] = value;
    } else {
        size_t offset;
        if (gs_cart_offset(machine, address, &offset))
            gs_flash_write(machine, offset, value);
    }
}

#ifndef GS_VBLANK_TICK_OFFSET
#define GS_VBLANK_TICK_OFFSET 0
#endif

bool gs_get_guest_fault(const gs_machine *machine, gs_guest_fault *fault)
{
    if (!machine || !fault || machine->run.fault.cpu == GS_CPU_NONE)
        return false;
    *fault = machine->run.fault;
    return true;
}

gs_status gs_run_frame(gs_machine *machine, uint32_t buttons, gs_frame *frame)
{
    if (!machine || !frame || (buttons & ~(uint32_t)GS_BUTTONS))
        return GS_INVALID_ARGUMENT;
    *frame = (gs_frame){0};
    if (!machine->cart_bytes)
        return GS_NO_CART;
    frame->ticks = machine->run.now;
    if (machine->run.fault.cpu != GS_CPU_NONE ||
        machine->run.now > UINT64_MAX - 2 * GS_FRAME_TICKS)
        return GS_GUEST_FAULT;

    size_t samples = 0;
    machine->run.clock_written = false;
    /* The gated power switch asserts NMI on release. */
    if ((machine->run.buttons & GS_POWER) && !(buttons & GS_POWER) &&
        (machine->run.io[0xb3] & 4u))
        machine->run.power_nmi_pending = true;
    machine->run.buttons = buttons;
    unsigned phase = frame_phase(machine->run.now);
    unsigned length = (GS_HEIGHT * LINE_TICKS + GS_FRAME_TICKS - phase) % GS_FRAME_TICKS;
    if (!length)
        length = GS_FRAME_TICKS;
    for (unsigned tick = 0; tick < length; ++tick, phase = phase + 1 == GS_FRAME_TICKS ? 0 : phase + 1) {
        if (phase == 0)
            machine->run.video[0x10] &= (uint8_t)~0x40;
        /* The last visible line is drawn when a call ends, below. */
        if (phase && phase % LINE_TICKS == 0 && phase / LINE_TICKS <= GS_HEIGHT - 1)
            gs_draw_line(machine, phase / LINE_TICKS - 1);
        if (phase == GS_HEIGHT * LINE_TICKS + GS_VBLANK_TICK_OFFSET) {
            if (!machine->run.trace.first_vblank)
                machine->run.trace.first_vblank = machine->run.now;
            machine->run.video[0x10] |= 0x40;
            machine->run.irq_pending = (machine->run.video[0] & 0x80) != 0 &&
                                       !gs_micro_dma(machine, 0x0b);
        }
        step_adc(machine);
        /* A requested power-on waits until the firmware is ready for it. */
        if (machine->run.power_on_requested && machine->run.main.halted &&
            (machine->run.io[0xb3] & 4u)) {
            machine->run.power_on_requested = false;
            machine->run.power_nmi_pending = true;
        }
        gs_main_step(machine);
        if (machine->run.fault.cpu == GS_CPU_NONE) {
            /* The video chip pulses at the end of lines 0 to 150 and of the
               last line of the frame, when 8000h bit 6 asks it to. */
            bool hblank = phase % LINE_TICKS == 0 && phase / LINE_TICKS < GS_HEIGHT &&
                          (machine->run.video[0] & 0x40);
            step_timers(machine, hblank);
            gs_sound_step(machine);
        }
        if (machine->run.fault.cpu != GS_CPU_NONE) {
            frame->ticks = machine->run.now;
            return GS_GUEST_FAULT;
        }
        ++machine->run.now;
        if (machine->run.now % GS_CLOCK == 0)
            gs_clock_tick(machine);
        if (machine->run.now % PSG_TICKS == 0)
            gs_psg_step(machine);
        if (machine->run.now % SAMPLE_TICKS == 0) {
            gs_audio_sample(machine, machine->run.audio + 2 * samples);
            ++samples;
        }
    }
    gs_draw_line(machine, GS_HEIGHT - 1);
    *frame = (gs_frame){machine->run.pixels, machine->run.audio, samples, machine->run.now};
    return GS_OK;
}
