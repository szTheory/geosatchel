#include "pocket.h"

/* The sound CPU's bus. */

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

void gs_sound_write(gs_machine *machine, uint16_t address, uint8_t value)
{
    if (address < 0x1000)
        machine->run.ram[0x3000 + address] = value;
    else if ((address == 0x4000 || address == 0x4001) && machine->run.io[0xb8] == 0x55)
        gs_psg_write(machine, address == 0x4000 ? 1u : 0u, value);
    else if (address == 0x8000)
        machine->run.io[0xbc] = value;
    else if (address == 0xc000 && !gs_micro_dma(machine, 0x0c))
        machine->run.sound_irq_pending = true;
}

/* Any port write acknowledges the interrupt request. */
void gs_sound_port_write(gs_machine *machine)
{
    machine->run.sound.irq = false;
}
