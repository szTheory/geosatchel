#include "pocket.h"

enum { Z80_C = 1, Z80_H = 0x10, Z80_PV = 4, Z80_Z = 0x40, Z80_S = 0x80 };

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

static uint8_t fetch(gs_machine *machine)
{
    return read_sound(machine, machine->run.sound.pc++);
}

static uint16_t fetch_word(gs_machine *machine)
{
    uint16_t low = fetch(machine);
    return (uint16_t)(low | (uint16_t)fetch(machine) << 8);
}

static void push(gs_machine *machine, uint16_t value)
{
    gs_sound_cpu *cpu = &machine->run.sound;
    write_sound(machine, --cpu->sp, (uint8_t)(value >> 8));
    write_sound(machine, --cpu->sp, (uint8_t)value);
}

static uint16_t pop(gs_machine *machine)
{
    gs_sound_cpu *cpu = &machine->run.sound;
    unsigned low = read_sound(machine, cpu->sp++);
    return (uint16_t)(low | (unsigned)read_sound(machine, cpu->sp++) << 8);
}

static uint16_t hl(const gs_sound_cpu *cpu)
{
    return (uint16_t)((unsigned)cpu->gpr[4] << 8 | cpu->gpr[5]);
}

static uint16_t pair(const gs_sound_cpu *cpu, unsigned code)
{
    if (code == 6)
        return cpu->sp;
    return (uint16_t)((unsigned)cpu->gpr[code] << 8 | cpu->gpr[code + 1]);
}

static void set_pair(gs_sound_cpu *cpu, unsigned code, uint16_t value)
{
    if (code == 6) {
        cpu->sp = value;
    } else {
        cpu->gpr[code] = (uint8_t)(value >> 8);
        cpu->gpr[code + 1] = (uint8_t)value;
    }
}

static unsigned parity(uint8_t value)
{
    value ^= value >> 4;
    value ^= value >> 2;
    value ^= value >> 1;
    return value & 1 ? 0 : Z80_PV;
}

static bool condition(const gs_sound_cpu *cpu, unsigned code)
{
    static const uint8_t flags[] = {Z80_Z, Z80_C, Z80_PV, Z80_S};
    return ((cpu->flags & flags[code >> 1]) != 0) == ((code & 1) != 0);
}

static uint8_t subtract(gs_sound_cpu *cpu, unsigned lhs, unsigned rhs, bool compare)
{
    uint8_t value = (uint8_t)(lhs - rhs);
    unsigned xy = compare ? rhs : value;
    cpu->flags = (uint8_t)((value & Z80_S) | (xy & 0x28) | (!value ? Z80_Z : 0) |
        ((lhs ^ rhs ^ value) & Z80_H) | (((lhs ^ rhs) & (lhs ^ value) & 0x80) ? Z80_PV : 0) |
        (lhs < rhs ? Z80_C : 0) | 0x02);
    return value;
}

static unsigned indexed(gs_machine *machine, uint16_t *index)
{
    gs_sound_cpu *cpu = &machine->run.sound;
    unsigned opcode = fetch(machine);
    if (opcode == 0x21) { /* LD IX/IY,nn */
        *index = fetch_word(machine);
        return 14;
    }
    if ((opcode & 0xcf) == 0x09) { /* ADD IX/IY,rr */
        unsigned code = (opcode >> 3) & 6;
        unsigned rhs = code == 4 ? *index : pair(cpu, code);
        unsigned sum = *index + rhs;
        cpu->flags = (uint8_t)((cpu->flags & 0xc4) | ((sum >> 8) & 0x28) |
                              (((*index ^ rhs ^ sum) >> 8) & Z80_H) | (sum >> 16));
        *index = (uint16_t)sum;
        return 15;
    }
    if (opcode == 0xe5) {
        push(machine, *index);
        return 15;
    }
    if (opcode == 0xe1) {
        *index = pop(machine);
        return 14;
    }
    if ((opcode >= 0x70 && opcode <= 0x77 && opcode != 0x76) ||
        (opcode & 0xc7) == 0x46 || opcode == 0x36) { /* LD via (IX/IY+d) */
        unsigned displacement = fetch(machine);
        if (displacement >= 0x80)
            displacement -= 0x100;
        uint16_t address = (uint16_t)(*index + displacement);
        if (opcode == 0x36)
            write_sound(machine, address, fetch(machine));
        else if (opcode >= 0x70 && opcode <= 0x77)
            write_sound(machine, address, cpu->gpr[opcode & 7]);
        else
            cpu->gpr[(opcode >> 3) & 7] = read_sound(machine, address);
        return 19;
    }
    return 0;
}

void gs_sound_step(gs_machine *machine)
{
    gs_sound_cpu *cpu = &machine->run.sound;
    if (!cpu->enabled || machine->run.now < cpu->next || (machine->run.now & 1))
        return;
    unsigned cost;
    bool can_irq = cpu->iff1 && !cpu->ei_delay;
    cpu->ei_delay = false;
    if (cpu->nmi) {
        cpu->nmi = false;
        cpu->halted = false;
        /* NMI clears IFF1 and leaves IFF2 for RETN, even on nested entry. */
        cpu->iff1 = false;
        push(machine, cpu->pc);
        cpu->pc = 0x66;
        cost = 11;
    } else if (cpu->irq && can_irq && cpu->interrupt_mode == 1) {
        cpu->halted = false;
        cpu->iff1 = cpu->iff2 = false;
        push(machine, cpu->pc);
        cpu->pc = 0x38;
        cost = 13;
    } else {
        if (cpu->halted)
            return;
        uint16_t pc = cpu->pc;
        uint8_t opcode = fetch(machine);
        uint16_t address;
        uint8_t *a = &cpu->gpr[7];
        switch (opcode) {
        case 0x00: cost = 4; break;
        case 0x06: case 0x0e: case 0x16: case 0x1e:
        case 0x26: case 0x2e: case 0x3e:
            cpu->gpr[opcode >> 3] = fetch(machine);
            cost = 7;
            break;
        case 0x01: case 0x11: case 0x21: {
            unsigned pair = opcode >> 3;
            cpu->gpr[pair + 1] = fetch(machine);
            cpu->gpr[pair] = fetch(machine);
            cost = 10;
            break;
        }
        case 0x07: /* RLCA */
            cpu->flags = (uint8_t)((cpu->flags & (Z80_S | Z80_Z | Z80_PV)) | (*a >> 7));
            *a = (uint8_t)((*a << 1) | (cpu->flags & Z80_C));
            cpu->flags |= *a & 0x28;
            cost = 4;
            break;
        case 0x0f: /* RRCA */
            cpu->flags = (uint8_t)((cpu->flags & (Z80_S | Z80_Z | Z80_PV)) | (*a & Z80_C));
            *a = (uint8_t)((*a >> 1) | ((cpu->flags & Z80_C) << 7));
            cpu->flags |= *a & 0x28;
            cost = 4;
            break;
        case 0x08: { /* EX AF,AF' */
            uint8_t saved_a = *a;
            uint8_t saved_flags = cpu->flags;
            *a = cpu->a_alt;
            cpu->flags = cpu->flags_alt;
            cpu->a_alt = saved_a;
            cpu->flags_alt = saved_flags;
            cost = 4;
            break;
        }
        case 0x31: cpu->sp = fetch_word(machine); cost = 10; break;
        case 0x36: write_sound(machine, hl(cpu), fetch(machine)); cost = 10; break;
        case 0x03: case 0x13: case 0x23: case 0x33: {
            unsigned code = opcode >> 3;
            set_pair(cpu, code, (uint16_t)(pair(cpu, code) + 1));
            cost = 6;
            break;
        }
        case 0x0b: case 0x1b: case 0x2b: case 0x3b: {
            unsigned code = (opcode >> 3) & 6;
            set_pair(cpu, code, (uint16_t)(pair(cpu, code) - 1));
            cost = 6;
            break;
        }
        case 0x2f: /* CPL */
            *a ^= 0xff;
            cpu->flags = (uint8_t)((cpu->flags & 0xc5) | (*a & 0x28) | 0x12);
            cost = 4;
            break;
        case 0x18: case 0x20: case 0x28: case 0x30: case 0x38: {
            unsigned displacement = fetch(machine);
            unsigned flag = (opcode & 0x10) ? Z80_C : Z80_Z;
            cost = opcode == 0x18 ? 12 : 7;
            if (opcode == 0x18 || ((cpu->flags & flag) != 0) == ((opcode & 8) != 0)) {
                if (displacement >= 0x80)
                    displacement -= 0x100;
                cpu->pc = (uint16_t)(cpu->pc + displacement);
                cost = 12;
            }
            break;
        }
        case 0x3a: *a = read_sound(machine, fetch_word(machine)); cost = 13; break;
        case 0x0a: case 0x1a:
            *a = read_sound(machine, pair(cpu, opcode >> 3 & 2u));
            cost = 7;
            break;
        case 0x02: case 0x12:
            write_sound(machine, pair(cpu, opcode >> 3 & 2u), *a);
            cost = 7;
            break;
        case 0x32:
            address = fetch_word(machine);
            write_sound(machine, address, *a);
            cost = 13;
            break;
        case 0x76: cpu->halted = true; cost = 4; break;
        case 0xc3: cpu->pc = fetch_word(machine); cost = 10; break;
        case 0xe9: cpu->pc = hl(cpu); cost = 4; break;
        case 0xc0: case 0xc8: case 0xd0: case 0xd8: /* RET cc */
        case 0xe0: case 0xe8: case 0xf0: case 0xf8:
            cost = 5;
            if (condition(cpu, (opcode >> 3) & 7)) {
                cpu->pc = pop(machine);
                cost += 6;
            }
            break;
        case 0xc2: case 0xca: case 0xd2: case 0xda: /* JP cc,nn */
        case 0xe2: case 0xea: case 0xf2: case 0xfa:
            address = fetch_word(machine);
            if (condition(cpu, (opcode >> 3) & 7))
                cpu->pc = address;
            cost = 10;
            break;
        case 0x80: case 0x81: case 0x82: case 0x83:
        case 0x84: case 0x85: case 0x86: case 0x87:
        case 0xc6: { /* ADD A,r/(HL)/n */
            unsigned lhs = *a;
            unsigned code = opcode & 7;
            unsigned rhs = opcode == 0xc6 ? fetch(machine) :
                           code == 6 ? read_sound(machine, hl(cpu)) : cpu->gpr[code];
            unsigned sum = lhs + rhs;
            *a = (uint8_t)sum;
            cpu->flags = (uint8_t)((*a & 0xa8) | (!*a ? Z80_Z : 0) |
                ((lhs ^ rhs ^ *a) & Z80_H) | ((~(lhs ^ rhs) & (lhs ^ *a) & 0x80) ? Z80_PV : 0) |
                (sum >> 8));
            cost = code == 6 ? 7 : 4;
            break;
        }
        case 0xc7: case 0xcf: case 0xd7: case 0xdf:
        case 0xe7: case 0xef: case 0xf7: case 0xff:
            push(machine, cpu->pc);
            cpu->pc = opcode & 0x38;
            cost = 11;
            break;
        case 0xc9: cpu->pc = pop(machine); cost = 10; break;
        case 0x90: case 0x91: case 0x92: case 0x93:
        case 0x94: case 0x95: case 0x96: case 0x97:
        case 0xb8: case 0xb9: case 0xba: case 0xbb:
        case 0xbc: case 0xbd: case 0xbe: case 0xbf:
        case 0xd6: case 0xfe: { /* SUB / CP r/(HL)/n */
            unsigned code = opcode & 7;
            unsigned rhs = opcode >= 0xd0 ? fetch(machine) :
                           code == 6 ? read_sound(machine, hl(cpu)) : cpu->gpr[code];
            bool compare = (opcode & 0x28) == 0x28;
            uint8_t value = subtract(cpu, *a, rhs, compare);
            if (!compare)
                *a = value;
            cost = code == 6 ? 7 : 4;
            break;
        }
        case 0xa0: case 0xa1: case 0xa2: case 0xa3:
        case 0xa4: case 0xa5: case 0xa6: case 0xa7:
        case 0xa8: case 0xa9: case 0xaa: case 0xab:
        case 0xac: case 0xad: case 0xae: case 0xaf:
        case 0xb0: case 0xb1: case 0xb2: case 0xb3:
        case 0xb4: case 0xb5: case 0xb6: case 0xb7:
        case 0xe6: case 0xee: case 0xf6: { /* AND/XOR/OR r/(HL)/n */
            unsigned code = opcode & 7;
            unsigned rhs = opcode >= 0xe0 ? fetch(machine) :
                           code == 6 ? read_sound(machine, hl(cpu)) : cpu->gpr[code];
            unsigned operation = opcode & 0x18;
            *a = (uint8_t)(operation == 0 ? *a & rhs : operation == 8 ? *a ^ rhs : *a | rhs);
            cpu->flags = (uint8_t)((*a & 0xa8) | (!*a ? Z80_Z : 0) | parity(*a) |
                                   (operation == 0 ? Z80_H : 0));
            cost = code == 6 ? 7 : 4;
            break;
        }
        case 0xdd: case 0xfd:
            cost = indexed(machine, opcode == 0xdd ? &cpu->ix : &cpu->iy);
            if (cost)
                break;
            machine->run.fault = (gs_guest_fault){GS_CPU_Z80, pc, opcode};
            return;
        case 0xc4: case 0xcc: case 0xd4: case 0xdc: /* CALL cc,nn */
        case 0xe4: case 0xec: case 0xf4: case 0xfc:
        case 0xcd:
            address = fetch_word(machine);
            cost = 10;
            if (opcode == 0xcd || condition(cpu, (opcode >> 3) & 7)) {
                push(machine, cpu->pc);
                cpu->pc = address;
                cost += 7;
            }
            break;
        case 0xc5: case 0xd5: case 0xe5: {
            unsigned pair = (opcode >> 3) & 6u;
            push(machine, (uint16_t)((unsigned)cpu->gpr[pair] << 8 | cpu->gpr[pair + 1]));
            cost = 11;
            break;
        }
        case 0xf5:
            push(machine, (uint16_t)((unsigned)*a << 8 | cpu->flags));
            cost = 11;
            break;
        case 0xc1: case 0xd1: case 0xe1: {
            unsigned pair = (opcode >> 3) & 6u;
            uint16_t value = pop(machine);
            cpu->gpr[pair] = (uint8_t)(value >> 8);
            cpu->gpr[pair + 1] = (uint8_t)value;
            cost = 10;
            break;
        }
        case 0xf1: {
            uint16_t value = pop(machine);
            *a = (uint8_t)(value >> 8);
            cpu->flags = (uint8_t)value;
            cost = 10;
            break;
        }
        case 0xd3: /* The port write acknowledges the sound CPU interrupt. */
            (void)fetch(machine);
            cpu->irq = false;
            cost = 11;
            break;
        case 0xf3: cpu->iff1 = cpu->iff2 = false; cost = 4; break; /* DI */
        case 0xfb: /* EI accepts a pending IRQ after the following instruction. */
            cpu->iff1 = cpu->iff2 = true;
            cpu->ei_delay = true;
            cost = 4;
            break;
        case 0xed: {
            unsigned sub = fetch(machine);
            if ((sub & 0xc7) == 0x44) { /* NEG */
                *a = subtract(cpu, 0, *a, false);
                cost = 8;
                break;
            }
            if (sub == 0x56) { /* IM 1 */
                cpu->interrupt_mode = 1;
                cost = 8;
                break;
            }
            if (sub == 0x45 || sub == 0x4d) { /* RETN / RETI */
                cpu->iff1 = cpu->iff2;
                cpu->pc = pop(machine);
                cost = 14;
                break;
            }
            if (sub == 0xa0 || sub == 0xb0) { /* LDI / LDIR */
                uint8_t value = read_sound(machine, hl(cpu));
                write_sound(machine, pair(cpu, 2), value);
                set_pair(cpu, 2, (uint16_t)(pair(cpu, 2) + 1));
                set_pair(cpu, 4, (uint16_t)(hl(cpu) + 1));
                uint16_t count = (uint16_t)(pair(cpu, 0) - 1);
                set_pair(cpu, 0, count);
                unsigned sum = *a + value;
                cpu->flags = (uint8_t)((cpu->flags & (Z80_S | Z80_Z | Z80_C)) |
                    (sum & 8) | ((sum & 2) << 4) | (count ? Z80_PV : 0));
                cost = 16;
                if (count && sub == 0xb0) {
                    cpu->pc = pc;
                    cost = 21;
                }
                break;
            }
            }
            /* fall through */
        default:
            if ((opcode & 0xc6) == 0x04) { /* INC/DEC r or (HL) */
                unsigned code = opcode >> 3;
                bool down = (opcode & 1) != 0;
                uint8_t old = code == 6 ? read_sound(machine, hl(cpu)) : cpu->gpr[code];
                uint8_t value = (uint8_t)(old + (down ? -1 : 1));
                cpu->flags = (uint8_t)((cpu->flags & Z80_C) | (value & 0xa8) |
                    (!value ? Z80_Z : 0) | ((old ^ value) & Z80_H) |
                    (old == (down ? 0x80 : 0x7f) ? Z80_PV : 0) | (down ? 0x02 : 0));
                if (code == 6)
                    write_sound(machine, hl(cpu), value);
                else
                    cpu->gpr[code] = value;
                cost = code == 6 ? 11 : 4;
                break;
            }
            if (opcode >= 0x40 && opcode < 0x80) { /* LD r,r or (HL) */
                unsigned source = opcode & 7;
                unsigned dest = (opcode >> 3) & 7;
                uint8_t value = source == 6 ? read_sound(machine, hl(cpu)) : cpu->gpr[source];
                if (dest == 6)
                    write_sound(machine, hl(cpu), value);
                else
                    cpu->gpr[dest] = value;
                cost = source == 6 || dest == 6 ? 7 : 4;
                break;
            }
            machine->run.fault = (gs_guest_fault){GS_CPU_Z80, pc, opcode};
            return;
        }
    }
    cpu->next = machine->run.now + 2u * cost;
}
