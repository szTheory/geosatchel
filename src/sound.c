#include "pocket.h"

/* The sound CPU's bus and the tone generator. */

uint8_t gs_sound_read(gs_machine *machine, uint16_t address)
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

void gs_sound_write(gs_machine *machine, uint16_t address, uint8_t value)
{
    if (address < 0x1000)
        machine->run.ram[0x3000 + address] = value;
    else if (address == 0x4000 || address == 0x4001)
        tone_write(machine, address == 0x4000 ? 1u : 0u, value);
    else if (address == 0x8000)
        machine->run.io[0xbc] = value;
    else if (address == 0xc000)
        machine->run.sound_irq_pending = true;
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

/* Any port write acknowledges the interrupt request. */
void gs_sound_port_write(gs_machine *machine)
{
    machine->run.sound.irq = false;
}
