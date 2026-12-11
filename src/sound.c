#include "pocket.h"

static uint8_t read_sound(gs_machine *machine, uint16_t address)
{
    if (address < 0x1000)
        return machine->run.ram[0x3000 + address];
    if (address == 0x8000) {
        machine->run.trace.sound_read_tick = machine->run.now;
        return machine->run.io[0xbc];
    }
    return 0xff;
}

static void tone_write(gs_machine *machine, unsigned channel, uint8_t data)
{
    gs_tone *tone = &machine->run.tone;
    if (data & 0x80)
        tone->latch[channel] = (data >> 4) & 7;
    switch (tone->latch[channel]) {
    case 0:
        /* The left port supplies the tone divider shared by both outputs. */
        if (channel != 0)
            break;
        if (data & 0x80)
            tone->period = (uint16_t)((tone->period & 0x3f0) | (data & 15));
        else
            tone->period = (uint16_t)((tone->period & 15) | ((data & 63) << 4));
        tone->phase_start = machine->run.now;
        break;
    case 1:
        tone->volume[channel] = data & 15;
        break;
    }
}

static void write_sound(gs_machine *machine, uint16_t address, uint8_t value)
{
    if (address < 0x1000)
        machine->run.ram[0x3000 + address] = value;
    else if (address == 0x4000 || address == 0x4001)
        tone_write(machine, address == 0x4000 ? 1u : 0u, value);
    else if (address == 0x8000)
        machine->run.io[0xbc] = value;
}

void gs_tone_sample(const gs_machine *machine, int16_t *stereo)
{
    const gs_tone *tone = &machine->run.tone;
    static const int16_t levels[] = {
        4096, 3254, 2584, 2053, 1631, 1295, 1029, 817,
        649, 516, 410, 326, 259, 206, 163, 0
    };
    unsigned phase = 0;
    if (tone->period)
        phase = (unsigned)(((machine->run.now - tone->phase_start) / (32u * tone->period)) & 1u);
    for (unsigned i = 0; i < 2; ++i) {
        int16_t amplitude = machine->run.io[0xb8] == 0x55 && tone->period ?
                            levels[tone->volume[i]] : 0;
        stereo[i] = phase ? (int16_t)-amplitude : amplitude;
    }
}

static uint8_t fetch(gs_machine *machine)
{
    return read_sound(machine, machine->run.sound.pc++);
}

static uint16_t fetch_word(gs_machine *machine)
{
    uint16_t low = fetch(machine);
    return (uint16_t)(low | (uint16_t)fetch(machine) << 8);
}

void gs_sound_step(gs_machine *machine)
{
    gs_sound_cpu *cpu = &machine->run.sound;
    if (!cpu->enabled || machine->run.now < cpu->next || (machine->run.now & 1))
        return;
    unsigned cost;
    if (cpu->nmi) {
        cpu->nmi = false;
        cpu->halted = false;
        write_sound(machine, --cpu->sp, (uint8_t)(cpu->pc >> 8));
        write_sound(machine, --cpu->sp, (uint8_t)cpu->pc);
        cpu->pc = 0x66;
        cost = 11;
    } else {
        if (cpu->halted)
            return;
        uint16_t pc = cpu->pc;
        uint8_t opcode = fetch(machine);
        uint16_t address;
        uint16_t low;
        switch (opcode) {
        case 0x31: cpu->sp = fetch_word(machine); cost = 10; break;
        case 0x3a: cpu->a = read_sound(machine, fetch_word(machine)); cost = 13; break;
        case 0x3e: cpu->a = fetch(machine); cost = 7; break;
        case 0x32:
            address = fetch_word(machine);
            write_sound(machine, address, cpu->a);
            cost = 13;
            break;
        case 0x76: cpu->halted = true; cost = 4; break;
        case 0xc3: cpu->pc = fetch_word(machine); cost = 10; break;
        case 0xed:
            if (fetch(machine) == 0x45) { /* RETN */
                low = read_sound(machine, cpu->sp++);
                cpu->pc = (uint16_t)(low | (uint16_t)read_sound(machine, cpu->sp++) << 8);
                cost = 14;
                break;
            }
            /* fall through */
        default:
            machine->run.fault = true;
            machine->run.trace.fault_pc = 0x7000u + pc;
            machine->run.trace.fault_opcode = opcode;
            return;
        }
    }
    cpu->next = machine->run.now + 2u * cost;
}
