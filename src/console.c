/* What the handheld keeps while it is off: RAM, registers, the clock and the
   halted main CPU. A real console is only reset when its battery goes in; the
   power button wakes it from this state, whatever cartridge is now in it. */
#include "pocket.h"

#include <stdlib.h>
#include <string.h>

/* RAM offsets of the language at 6F87h and of the firmware's 16-bit sum over
   its settings at 6C14h. */
enum { RTC = 0x91, SYSTEM_LANGUAGE = 0x2f87, SETTINGS_SUM = 0x2c14 };
/* The firmware builds its power-off tasks from 6000h up, on whatever stack the
   game left. RAM offsets: the lowest stack pointer whose frames can reach the
   tables, their end, where the stack goes instead, and how much of it. */
enum { TABLES_REACH = 0x1c00, TABLES_END = 0x2800, REFUGE = 0x1f00, STACK_BYTES = 0x100 };
static const uint8_t magic[] = {'G', 'S', 'C', 'S'};

void gs_console_settings(const gs_machine *machine, uint8_t settings[GS_CONSOLE_SETTINGS_BYTES])
{
    /* The stock firmware sums these bytes. Compare the bytes themselves so
       two different settings with the same sum still register as a change. */
    const uint8_t *ram = machine->run.ram;
    settings[0] = ram[SYSTEM_LANGUAGE];
    memcpy(settings + 1, ram + 0x2c25, 7);
    settings[8] = ram[0x2f94];
}

bool gs_is_powered_off(const gs_machine *machine)
{
    return machine && machine->run.main.halted && machine->run.main.pc >= FIRMWARE_BASE &&
           machine->run.io[0xb8] == 0xaa && machine->run.io[0xb9] == 0xaa;
}

gs_status gs_reset_preserving_memory(gs_machine *machine)
{
    if (!machine)
        return GS_INVALID_ARGUMENT;
    if (!machine->cart_bytes)
        return GS_NO_CART;
    /* The battery keeps RAM and the clock while the console resets; every
       other register, the video and the sound chip start over. The snapshot is
       heap-owned so a small host stack (some libretro ports run the core thread
       with tens of KiB) cannot overflow it during a reset. */
    uint8_t *ram = malloc(sizeof(machine->run.ram));
    if (!ram)
        return GS_INVALID_ARGUMENT;
    uint8_t clock[7];
    memcpy(ram, machine->run.ram, sizeof(machine->run.ram));
    memcpy(clock, machine->run.io + RTC, sizeof(clock));
    gs_status status = gs_reset(machine);
    if (status == GS_OK) {
        memcpy(machine->run.ram, ram, sizeof(machine->run.ram));
        memcpy(machine->run.io + RTC, clock, sizeof(clock));
    }
    free(ram);
    return status;
}

void gs_power_on(gs_machine *machine)
{
    if (machine)
        machine->run.power_on_requested = true;
}

gs_status gs_power_off(gs_machine *machine)
{
    if (!machine)
        return GS_INVALID_ARGUMENT;
    if (!machine->cart_bytes)
        return GS_NO_CART;
#ifndef GS_TEST_POWER_ON_MUTATION
    /* start_console requests power-on on every load, but a guest that never
       halts leaves the request pending. A surviving request would re-arm the
       power NMI after this power-off halts the guest, so cancel it here. */
    machine->run.power_on_requested = false;
#endif
    /* A stack that reaches those tables (Crush Roller's ends near 6020h) is
       overwritten and the firmware returns into data, so move it first. */
    uint32_t sp = machine->run.main.sp;
    if (!gs_is_powered_off(machine) && sp >= 0x4000u + TABLES_REACH && sp < 0x4000u + TABLES_END) {
        memmove(machine->run.ram + REFUGE, machine->run.ram + (sp - 0x4000u), STACK_BYTES);
        machine->run.main.sp = 0x4000u + REFUGE;
    }
    gs_frame frame;
    for (unsigned i = 0; !gs_is_powered_off(machine); ++i) {
        if (i == GS_POWER_OFF_FRAMES)
            return GS_STILL_POWERED;
        /* The switch acts on release. */
        gs_status status = gs_run_frame(machine, i == 0 ? GS_POWER : 0, &frame);
        if (status != GS_OK)
            return status;
    }
    return GS_OK;
}

static unsigned from_bcd(uint8_t value)
{
    return (value >> 4) * 10u + (value & 15u);
}

static uint8_t to_bcd(unsigned value)
{
    return (uint8_t)((value / 10) << 4 | value % 10);
}

static unsigned days_in(unsigned year, unsigned month)
{
    static const uint8_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12)
        return 31;
    return days[month - 1] + (month == 2 && year % 4 == 0);
}

/* The clock counts BCD year, month, day, hour, minute and second, then holds
   the years since a leap year and the weekday. */
static void set_weekday(uint8_t *rtc, unsigned weekday)
{
    rtc[6] = (uint8_t)((from_bcd(rtc[0]) % 4) << 4 | weekday % 7);
}

void gs_clock_tick(gs_machine *machine)
{
    uint8_t *rtc = machine->run.io + RTC;
    unsigned year = from_bcd(rtc[0]), month = from_bcd(rtc[1]), day = from_bcd(rtc[2]);
    if (!month || !day)
        return; /* The firmware has not set a date yet. */
    unsigned value = from_bcd(rtc[5]) + 1;
    rtc[5] = to_bcd(value % 60);
    if (value < 60)
        return;
    value = from_bcd(rtc[4]) + 1;
    rtc[4] = to_bcd(value % 60);
    if (value < 60)
        return;
    value = from_bcd(rtc[3]) + 1;
    rtc[3] = to_bcd(value % 24);
    if (value < 24)
        return;
    unsigned weekday = (rtc[6] & 15u) + 1;
    if (++day > days_in(year, month)) {
        day = 1;
        if (++month > 12) {
            month = 1;
            year = (year + 1) % 100;
        }
    }
    rtc[0] = to_bcd(year);
    rtc[1] = to_bcd(month);
    rtc[2] = to_bcd(day);
    set_weekday(rtc, weekday);
}

gs_status gs_set_clock(gs_machine *machine, const gs_clock *clock)
{
    /* The console's two-digit year covers 1990 to 2089. */
    if (!machine || !clock || clock->year < 1990 || clock->year > 2089 ||
        clock->month < 1 || clock->month > 12 || clock->day < 1 ||
        clock->day > days_in(clock->year % 100u, clock->month) ||
        clock->hour > 23 || clock->minute > 59 || clock->second > 59)
        return GS_INVALID_ARGUMENT;
    static const uint8_t offsets[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    unsigned year = clock->year - (clock->month < 3);
    unsigned weekday = (year + year / 4 - year / 100 + year / 400 +
                        offsets[clock->month - 1] + clock->day) % 7;
    uint8_t *rtc = machine->run.io + RTC;
    rtc[0] = to_bcd(clock->year % 100u);
    rtc[1] = to_bcd(clock->month);
    rtc[2] = to_bcd(clock->day);
    rtc[3] = to_bcd(clock->hour);
    rtc[4] = to_bcd(clock->minute);
    rtc[5] = to_bcd(clock->second);
    set_weekday(rtc, weekday);
    return GS_OK;
}

gs_status gs_set_language(gs_machine *machine, gs_language language)
{
    if (!machine || (language != GS_LANGUAGE_JAPANESE && language != GS_LANGUAGE_ENGLISH))
        return GS_INVALID_ARGUMENT;
    /* The firmware runs first-time setup again if the sum disagrees. */
    uint8_t *ram = machine->run.ram;
    unsigned sum = ram[SETTINGS_SUM] | (unsigned)ram[SETTINGS_SUM + 1] << 8;
    sum += (unsigned)language - ram[SYSTEM_LANGUAGE];
    ram[SETTINGS_SUM] = (uint8_t)sum;
    ram[SETTINGS_SUM + 1] = (uint8_t)(sum >> 8);
    ram[SYSTEM_LANGUAGE] = (uint8_t)language;
    return GS_OK;
}

/* One field list serves both directions so they cannot drift apart. */
typedef struct {
    uint8_t *bytes;
    bool load;
} stream;

static void field(stream *s, uint32_t *value, unsigned width)
{
    if (s->load) {
        *value = 0;
        for (unsigned i = 0; i < width; ++i)
            *value |= (uint32_t)s->bytes[i] << (8 * i);
    } else {
        for (unsigned i = 0; i < width; ++i)
            s->bytes[i] = (uint8_t)(*value >> (8 * i));
    }
    s->bytes += width;
}

static void registers(stream *s, gs_main_cpu *cpu)
{
    field(s, &cpu->pc, 4);
    field(s, &cpu->sp, 4);
    for (unsigned bank = 0; bank < 4; ++bank)
        for (unsigned i = 0; i < 4; ++i)
            field(s, &cpu->bank[bank][i], 4);
    for (unsigned i = 0; i < 3; ++i)
        field(s, &cpu->index[i], 4);
    for (unsigned i = 0; i < 4; ++i) {
        field(s, &cpu->dma_source[i], 4);
        field(s, &cpu->dma_dest[i], 4);
        field(s, &cpu->dma_count[i], 4);
        field(s, &cpu->dma_mode[i], 4);
    }
    field(s, &cpu->interrupt_nesting, 4);
    uint32_t status = cpu->sr, flags = cpu->alternate_flags;
    field(s, &status, 2);
    field(s, &flags, 1);
    cpu->sr = (uint16_t)status;
    cpu->alternate_flags = (uint8_t)flags;
}

enum { HEADER = 8, RAM_AT = HEADER, IO_AT = RAM_AT + 0x4000, CPU_AT = IO_AT + 0xc0,
       CPU_BYTES = (2 + 16 + 3 + 16 + 1) * 4 + 3 };
_Static_assert(CPU_AT + CPU_BYTES == GS_CONSOLE_BYTES, "console state size");

gs_status gs_console_save(const gs_machine *machine, void *state, size_t bytes)
{
    if (!machine || !state || bytes != GS_CONSOLE_BYTES)
        return GS_INVALID_ARGUMENT;
    if (!gs_is_powered_off(machine))
        return GS_STILL_POWERED;
    uint8_t *out = state;
    memcpy(out, magic, sizeof(magic));
    out[4] = GS_CONSOLE_VERSION;
    out[5] = out[6] = out[7] = 0;
    memcpy(out + RAM_AT, machine->run.ram, 0x4000);
    memcpy(out + IO_AT, machine->run.io, 0xc0);
    gs_main_cpu cpu = machine->run.main;
    registers(&(stream){out + CPU_AT, false}, &cpu);
    return GS_OK;
}

gs_status gs_console_restore(gs_machine *machine, const void *state, size_t bytes)
{
    if (!machine || !state)
        return GS_INVALID_ARGUMENT;
    if (!machine->cart_bytes)
        return GS_NO_CART;
    const uint8_t *in = state;
    if (bytes != GS_CONSOLE_BYTES || memcmp(in, magic, sizeof(magic)) != 0 ||
        in[4] != GS_CONSOLE_VERSION || in[5] || in[6] || in[7])
        return GS_BAD_CONSOLE_STATE;
    gs_main_cpu cpu = {.halted = true};
    uint8_t copy[CPU_BYTES];
    memcpy(copy, in + CPU_AT, sizeof(copy));
    registers(&(stream){copy, true}, &cpu);
    if (cpu.pc < FIRMWARE_BASE || cpu.pc > 0xffffff ||
        in[IO_AT + 0xb8] != 0xaa || in[IO_AT + 0xb9] != 0xaa)
        return GS_BAD_CONSOLE_STATE;
    cpu.next = machine->run.now;
    machine->run.main = cpu;
    memcpy(machine->run.ram, in + RAM_AT, 0x4000);
    memcpy(machine->run.io, in + IO_AT, 0xc0);
    return GS_OK;
}
