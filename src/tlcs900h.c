#include "pocket.h"

enum { ZERO = 0x40, SIGN = 0x80, HALF_CARRY = 0x10, PARITY = 0x04 };

static uint32_t read_le(const gs_machine *machine, uint32_t address, unsigned bytes)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        value |= (uint32_t)gs_bus_read(machine, address + i) << (8 * i);
    return value;
}

static uint32_t fetch(gs_machine *machine, unsigned bytes)
{
    uint32_t value = read_le(machine, machine->run.main.pc, bytes);
    machine->run.main.pc = (machine->run.main.pc + bytes) & 0xffffff;
    return value;
}

static void push(gs_machine *machine, uint32_t value, unsigned bytes)
{
    gs_main_cpu *cpu = &machine->run.main;
    cpu->sp -= bytes;
    for (unsigned i = 0; i < bytes; ++i)
        gs_bus_write(machine, cpu->sp + i, (uint8_t)(value >> (8 * i)));
}

static uint32_t pop(gs_machine *machine, unsigned bytes)
{
    gs_main_cpu *cpu = &machine->run.main;
    uint32_t value = read_le(machine, cpu->sp, bytes);
    cpu->sp += bytes;
    return value;
}

static void set_a(gs_main_cpu *cpu, uint8_t value)
{
    cpu->xwa = (cpu->xwa & UINT32_C(0xffffff00)) | value;
}

static unsigned accept_irq(gs_machine *machine, unsigned priority)
{
    gs_main_cpu *cpu = &machine->run.main;
    machine->run.irq_pending = false;
    push(machine, cpu->pc, 4);
    push(machine, cpu->sr, 2);
    cpu->sr = (uint16_t)((cpu->sr & 0x8fff) | ((priority + 1) << 12));
    cpu->pc = read_le(machine, 0xffff2c, 4) & 0xffffff;
    cpu->halted = false;
    machine->run.trace.irq_tick = machine->run.now;
    machine->run.trace.irq_pc = cpu->pc;
    ++machine->run.trace.irq_count;
    return 18;
}

static unsigned execute(gs_machine *machine, uint8_t opcode)
{
    gs_main_cpu *cpu = &machine->run.main;
    uint32_t address;
    uint8_t sub;
    switch (opcode) {
    case 0x00: return 2;                                   /* NOP */
    case 0x05: cpu->halted = true; return 6;                /* HALT */
    case 0x06:                                             /* EI level */
        cpu->sr = (uint16_t)((cpu->sr & 0x8fff) | ((fetch(machine, 1) & 7) << 12));
        return 3;
    case 0x07:                                             /* RETI */
        cpu->sr = (uint16_t)pop(machine, 2);
        cpu->pc = pop(machine, 4) & 0xffffff;
        return 12;
    case 0x08:                                             /* LD (n),n */
        address = fetch(machine, 1);
        gs_bus_write(machine, address, (uint8_t)fetch(machine, 1));
        return 5;
    case 0x1b: cpu->pc = fetch(machine, 3); return 6;       /* JP nn */
    case 0x21: set_a(cpu, (uint8_t)fetch(machine, 1)); return 2; /* LD A,n */
    case 0x47: cpu->sp = fetch(machine, 4); return 5;       /* LD XSP,nn */
    case 0x60: case 0x66: case 0x68: case 0x6e: {          /* JR F/Z/T/NZ */
        int delta = (int)fetch(machine, 1);
        bool zero = (cpu->sr & ZERO) != 0;
        if (opcode == 0x68 || (opcode != 0x60 && zero == (opcode == 0x66))) {
            if (delta >= 128)
                delta -= 256;
            cpu->pc = (cpu->pc + (uint32_t)delta) & 0xffffff;
            return 5;
        }
        return 2;
    }
    case 0xb0:                                             /* JP T,(XWA) */
        if (fetch(machine, 1) == 0xd8) {
            cpu->pc = cpu->xwa & 0xffffff;
            return 8;
        }
        break;
    case 0xc1: case 0xc2:                                  /* LD A,(nn) */
        address = fetch(machine, opcode == 0xc1 ? 2u : 3u);
        if (fetch(machine, 1) == 0x21) {
            set_a(cpu, gs_bus_read(machine, address));
            return opcode == 0xc1 ? 6u : 7u;
        }
        break;
    case 0xc9:                                             /* AND A,n */
        if (fetch(machine, 1) == 0xcc) {
            uint8_t result = (uint8_t)(cpu->xwa & fetch(machine, 1));
            set_a(cpu, result);
            unsigned parity = (unsigned)(result ^ (result >> 4));
            parity ^= parity >> 2;
            parity ^= parity >> 1;
            cpu->sr = (uint16_t)((cpu->sr & 0xff00) | HALF_CARRY |
                       (result & SIGN) | (!result ? ZERO : 0) |
                       (!(parity & 1) ? PARITY : 0));
            return 3;
        }
        break;
    case 0xe2:                                             /* LD XWA,(nnn) */
        address = fetch(machine, 3);
        if (fetch(machine, 1) == 0x20) {
            cpu->xwa = read_le(machine, address, 4);
            return 9;
        }
        break;
    case 0xf1: case 0xf2:                                  /* LD (nn),n */
        address = fetch(machine, opcode == 0xf1 ? 2u : 3u);
        sub = (uint8_t)fetch(machine, 1);
        if (sub == 0) {
            gs_bus_write(machine, address, (uint8_t)fetch(machine, 1));
            return opcode == 0xf1 ? 7u : 8u;
        }
        if (sub == 0x41) {                                  /* LD (nn),A */
            gs_bus_write(machine, address, (uint8_t)cpu->xwa);
            return opcode == 0xf1 ? 6u : 7u;
        }
        break;
    }
    return 0;
}

void gs_main_step(gs_machine *machine)
{
    gs_main_cpu *cpu = &machine->run.main;
    if (machine->run.now < cpu->next)
        return;
    unsigned priority = machine->run.io[0x71] & 7u;
    if (machine->run.irq_pending && priority > 0 && priority < 7 &&
        priority >= ((cpu->sr >> 12) & 7u)) {
        cpu->next = machine->run.now + accept_irq(machine, priority);
    } else if (!cpu->halted) {
        uint32_t pc = cpu->pc;
        uint8_t opcode = (uint8_t)fetch(machine, 1);
        unsigned cost = execute(machine, opcode);
        if (cost) {
            cpu->next = machine->run.now + cost;
        } else {
            machine->run.fault = true;
            machine->run.trace.fault_pc = pc;
            machine->run.trace.fault_opcode = opcode;
        }
    }
}
