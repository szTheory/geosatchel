#ifndef GS_POCKET_H
#define GS_POCKET_H

#include "geosatchel.h"
#include <stdbool.h>

enum {
    CART_BASE = 0x200000, CART_HIGH_BASE = 0x800000, FIRMWARE_BASE = 0xff0000,
    LINE_TICKS = 515, LINES = 199, SAMPLE_TICKS = GS_CLOCK / GS_AUDIO_RATE, PSG_TICKS = 32,
    GS_CONSOLE_SETTINGS_BYTES = 9
};

typedef struct {
    uint16_t period[3], noise_period, count[4], lfsr;
    uint8_t attenuation[4][2], latch[2], noise_control;
    bool high[3];
    int32_t sum[2], input[2], blocked[2];
} gs_psg;

typedef struct {
    uint32_t pc, sp;
    uint32_t bank[4][4], index[3];
    uint32_t dma_source[4], dma_dest[4], dma_count[4], dma_mode[4], interrupt_nesting;
    uint16_t sr;
    uint8_t alternate_flags;
    bool halted;
    uint64_t next;
} gs_main_cpu;

typedef struct {
    uint16_t pc, sp, ix, iy;
    uint8_t gpr[8], gpr_alt[6], flags, a_alt, flags_alt, interrupt_mode, i, r;
    bool enabled, halted, nmi, irq, iff1, iff2, ei_delay;
    uint64_t next;
} gs_sound_cpu;

typedef struct {
    uint64_t first_vblank;
    uint64_t irq_tick;
    uint64_t sound_request_tick;
    uint64_t sound_read_tick;
    uint32_t reset_pc, irq_pc;
    unsigned irq_count;
} gs_trace;

struct gs_machine {
    uint8_t cart[GS_CART_MAX_BYTES];
    uint8_t firmware[GS_FIRMWARE_BYTES];
    size_t cart_bytes;
    bool original_pocket;
    bool flash_changed;
    uint32_t flash_revision; /* moves on every flash change; never rolls back */
    uint64_t identity; /* firmware, profile and cartridge as loaded */
    unsigned flash_state[2]; /* one per chip */
    struct {
        uint8_t ram[0x4000], video[0x4000], io[0xc0];
        uint8_t pixels[GS_WIDTH * GS_HEIGHT * 3];
        int16_t audio[GS_MAX_AUDIO_FRAMES * 2];
        gs_main_cpu main;
        gs_sound_cpu sound;
        gs_psg psg;
        gs_trace trace;
        gs_guest_fault fault;
        uint64_t now;
        uint32_t buttons;
        uint64_t adc_ready;
        uint16_t adc_result[4];
        uint16_t timer_prescale;
        uint8_t timer01_count[2], timer3_count;
        bool timer3_output;
        bool clock_written;
        bool irq_pending, sound_irq_pending, power_nmi_pending, power_on_requested;
    } run;
};

uint64_t gs_state_identity(const gs_machine *machine);
uint8_t gs_bus_read(gs_machine *machine, uint32_t address);
void gs_bus_write(gs_machine *machine, uint32_t address, uint8_t value);
/* A device raises interrupt vector number `vector` (the vector address / 4).
   Returns true when a micro-DMA channel started by that vector took it. */
bool gs_micro_dma(gs_machine *machine, unsigned vector);
bool gs_cart_offset(const gs_machine *machine, uint32_t address, size_t *offset);
uint8_t gs_flash_read(const gs_machine *machine, size_t offset);
void gs_flash_write(gs_machine *machine, size_t offset, uint8_t value);
void gs_main_step(gs_machine *machine);
void gs_sound_step(gs_machine *machine);
uint8_t gs_sound_read(gs_machine *machine, uint16_t address);
void gs_sound_write(gs_machine *machine, uint16_t address, uint8_t value);
void gs_sound_port_write(gs_machine *machine);
void gs_clock_tick(gs_machine *machine);
void gs_console_settings(const gs_machine *machine, uint8_t settings[GS_CONSOLE_SETTINGS_BYTES]);
void gs_draw_line(gs_machine *machine, unsigned line);
void gs_video_reset(gs_machine *machine);
void gs_psg_reset(gs_machine *machine);
void gs_psg_write(gs_machine *machine, unsigned side, uint8_t data);
void gs_psg_step(gs_machine *machine);
void gs_audio_sample(gs_machine *machine, int16_t *stereo);

#endif
