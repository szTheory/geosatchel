#include "pocket.h"

enum {
    SIGN = 0x80, ZERO = 0x40, HALF_CARRY = 0x10, PARITY = 0x04,
    OVERFLOW = 0x04, SUBTRACT = 0x02, CARRY = 0x01, RFP_SHIFT = 8
};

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

static void write_le(gs_machine *machine, uint32_t address, uint32_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i)
        gs_bus_write(machine, address + i, (uint8_t)(value >> (8 * i)));
}

static void push(gs_machine *machine, uint32_t value, unsigned bytes)
{
    gs_main_cpu *cpu = &machine->run.main;
    cpu->sp -= bytes;
    write_le(machine, cpu->sp, value, bytes);
}

static uint32_t pop(gs_machine *machine, unsigned bytes)
{
    gs_main_cpu *cpu = &machine->run.main;
    uint32_t value = read_le(machine, cpu->sp, bytes);
    cpu->sp += bytes;
    return value;
}

static uint32_t *reg32(gs_main_cpu *cpu, unsigned code)
{
    if (code < 4)
        return &cpu->bank[(cpu->sr >> RFP_SHIFT) & 3][code];
    if (code < 7)
        return &cpu->index[code - 4];
    return &cpu->sp;
}

static uint32_t *explicit_reg32(gs_main_cpu *cpu, unsigned selector)
{
    unsigned bank = selector >> 4;
    unsigned pair = (selector >> 2) & 3;
    switch (bank) {
    case 0: case 1: case 2: case 3: return &cpu->bank[bank][pair];
    case 0xd: return &cpu->bank[((cpu->sr >> RFP_SHIFT) - 1u) & 3u][pair];
    case 0xe: return reg32(cpu, pair);
    case 0xf: return reg32(cpu, 4 + pair);
    default: return NULL;
    }
}

static unsigned current_byte(unsigned code)
{
    return 0xe0u | ((code & 6u) << 1) | ((code & 1u) ^ 1u);
}

static void set_a(gs_main_cpu *cpu, uint8_t value)
{
    uint32_t *xwa = reg32(cpu, 0);
    *xwa = (*xwa & UINT32_C(0xffffff00)) | value;
}

static unsigned even_parity(unsigned value)
{
    value ^= value >> 8;
    value ^= value >> 4;
    value ^= value >> 2;
    value ^= value >> 1;
    return (value & 1) ? 0 : PARITY;
}

static void compare_byte(gs_main_cpu *cpu, unsigned lhs, unsigned rhs)
{
    unsigned result = (lhs - rhs) & 0xff;
    unsigned flags = (result & SIGN) | SUBTRACT;
    if (!result)
        flags |= ZERO;
    if ((lhs & 0xf) < (rhs & 0xf))
        flags |= HALF_CARRY;
    if (((lhs ^ rhs) & (lhs ^ result) & SIGN) != 0)
        flags |= OVERFLOW;
    if (lhs < rhs)
        flags |= CARRY;
    cpu->sr = (uint16_t)((cpu->sr & 0xff00) | flags);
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
    case 0x02: push(machine, cpu->sr, 2); return 3;        /* PUSH SR */
    case 0x03: cpu->sr = (uint16_t)pop(machine, 2); return 4; /* POP SR */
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
    case 0x0e:                                             /* RET */
        cpu->pc = pop(machine, 4) & 0xffffff;
        return 9;
    case 0x14: push(machine, *reg32(cpu, 0), 1); return 3; /* PUSH A */
    case 0x15: set_a(cpu, (uint8_t)pop(machine, 1)); return 4; /* POP A */
    case 0x17:                                             /* LDF n */
        cpu->sr = (uint16_t)((cpu->sr & 0xf8ff) | ((fetch(machine, 1) & 7) << RFP_SHIFT));
        return 2;
    case 0x1b: cpu->pc = fetch(machine, 3); return 6;       /* JP nn */
    case 0x1d:                                             /* CALL nnn */
        address = fetch(machine, 3);
        push(machine, cpu->pc, 4);
        cpu->pc = address;
        return 10;
    case 0x1e: {                                           /* CALR d16 */
        unsigned displacement = fetch(machine, 2);
        int32_t delta = (int32_t)displacement;
        if (displacement >= 0x8000)
            delta -= 0x10000;
        push(machine, cpu->pc, 4);
        cpu->pc = (cpu->pc + (uint32_t)delta) & 0xffffff;
        return 10;
    }
    case 0x21: set_a(cpu, (uint8_t)fetch(machine, 1)); return 2; /* LD A,n */
    case 0x28: case 0x29: case 0x2a: case 0x2b:             /* PUSH r16 */
    case 0x2c: case 0x2d: case 0x2e: case 0x2f:
        cpu->sp -= 2;
        write_le(machine, cpu->sp, *reg32(cpu, opcode & 7u), 2);
        return 3;
    case 0x30: case 0x31: case 0x32: case 0x33:             /* LD r16,nn */
    case 0x34: case 0x35: case 0x36: case 0x37: {
        uint32_t *reg = reg32(cpu, opcode & 7u);
        *reg = (*reg & UINT32_C(0xffff0000)) | fetch(machine, 2);
        return 3;
    }
    case 0x38: case 0x39: case 0x3a: case 0x3b:             /* PUSH r32 */
    case 0x3c: case 0x3d: case 0x3e: case 0x3f:
        cpu->sp -= 4;
        write_le(machine, cpu->sp, *reg32(cpu, opcode & 7u), 4);
        return 5;
    case 0x40: case 0x41: case 0x42: case 0x43:             /* LD r32,nnnn */
    case 0x44: case 0x45: case 0x46: case 0x47:
        *reg32(cpu, opcode & 7u) = fetch(machine, 4);
        return 5;
    case 0x58: case 0x59: case 0x5a: case 0x5b:             /* POP r32 */
    case 0x5c: case 0x5d: case 0x5e: case 0x5f:
        *reg32(cpu, opcode & 7u) = read_le(machine, cpu->sp, 4);
        cpu->sp += 4;
        return 6;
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
            cpu->pc = *reg32(cpu, 0) & 0xffffff;
            return 8;
        }
        break;
    case 0xc1: case 0xc2:                                  /* LD A,(nn) */
        address = fetch(machine, opcode == 0xc1 ? 2u : 3u);
        sub = (uint8_t)fetch(machine, 1);
        if (sub == 0x21) {
            set_a(cpu, gs_bus_read(machine, address));
            return opcode == 0xc1 ? 6u : 7u;
        }
        if (sub == 0x3f) {                                  /* CP (nn),n */
            unsigned immediate = fetch(machine, 1);
            compare_byte(cpu, gs_bus_read(machine, address), immediate);
            return opcode == 0xc1 ? 7u : 8u;
        }
        break;
    case 0xc7: case 0xc8: case 0xc9: case 0xca: case 0xcb:  /* Byte register prefix */
    case 0xcc: case 0xcd: case 0xce: case 0xcf: {
        unsigned selector = opcode == 0xc7 ? fetch(machine, 1) : current_byte(opcode);
        sub = (uint8_t)fetch(machine, 1);
        uint32_t *reg = explicit_reg32(cpu, selector);
        if (!reg)
            break;
        unsigned shift = (selector & 3) * 8;
        unsigned value;
        unsigned cycles = 2;
        if ((sub & 0xf8) == 0xd8) {                        /* CP r8,3-bit immediate */
            compare_byte(cpu, (*reg >> shift) & 0xff, sub & 7);
            return 2;
        }
        if ((sub & 0xf8) == 0x80) {                        /* ADD current r8,r8 */
            unsigned dest = current_byte(sub);
            uint32_t *destination = explicit_reg32(cpu, dest);
            unsigned dest_shift = (dest & 3) * 8;
            unsigned lhs = (*destination >> dest_shift) & 0xff;
            unsigned rhs = (*reg >> shift) & 0xff;
            unsigned sum = lhs + rhs;
            unsigned result = sum & 0xff;
            unsigned flags = result & SIGN;
            if (!result)
                flags |= ZERO;
            if ((lhs & 0xf) + (rhs & 0xf) > 0xf)
                flags |= HALF_CARRY;
            if ((~(lhs ^ rhs) & (lhs ^ result) & SIGN) != 0)
                flags |= OVERFLOW;
            if (sum > 0xff)
                flags |= CARRY;
            cpu->sr = (uint16_t)((cpu->sr & 0xff00) | flags);
            *destination = (*destination & ~(UINT32_C(0xff) << dest_shift)) |
                           (uint32_t)result << dest_shift;
            return 2;
        }
        if (sub == 0xcc) {                                  /* AND r8,n */
            value = ((*reg >> shift) & 0xff) & fetch(machine, 1);
            cpu->sr = (uint16_t)((cpu->sr & 0xff00) | HALF_CARRY |
                      (value & SIGN) | (!value ? ZERO : 0) | even_parity(value));
            cycles = 3;
        } else if (sub == 0x03) {                           /* LD r8,8-bit immediate */
            value = fetch(machine, 1);
            cycles = 3;
        } else if ((sub & 0xf8) == 0xa8) {                 /* LD r8,3-bit immediate */
            value = sub & 7u;
        } else {
            break;
        }
        *reg = (*reg & ~(UINT32_C(0xff) << shift)) | (uint32_t)value << shift;
        return cycles;
    }
    case 0xd7: case 0xd8: case 0xd9: case 0xda:            /* Word register prefix */
    case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf: {
        unsigned selector = opcode == 0xd7 ? fetch(machine, 1) : 0;
        sub = (uint8_t)fetch(machine, 1);
        uint32_t *reg = opcode == 0xd7 ? explicit_reg32(cpu, selector) : reg32(cpu, opcode & 7u);
        if (!reg)
            break;
        unsigned shift = (selector & 2u) * 8;
        uint16_t value;
        unsigned cycles = 2;
        if ((sub & 0xf8) == 0x68) {                        /* DEC n,r16 */
            unsigned amount = sub & 7u;
            value = (uint16_t)((*reg >> shift) - (amount ? amount : 8));
        } else if ((sub & 0xf8) == 0xa8) {                 /* LD r16,3-bit immediate */
            value = sub & 7u;
        } else if (sub == 0x03) {                           /* LD r16,16-bit immediate */
            value = (uint16_t)fetch(machine, 2);
            cycles = 4;
        } else if ((sub & 0xf8) == 0xd0) {                 /* XOR current r16,r16 */
            uint32_t *destination = reg32(cpu, sub & 7u);
            uint16_t result = (uint16_t)(*destination ^ (*reg >> shift));
            *destination = (*destination & UINT32_C(0xffff0000)) | result;
            cpu->sr = (uint16_t)((cpu->sr & 0xff00) | ((result >> 8) & SIGN) |
                                 (!result ? ZERO : 0) | even_parity(result));
            return 2;
        } else {
            break;
        }
        *reg = (*reg & ~(UINT32_C(0xffff) << shift)) | (uint32_t)value << shift;
        return cycles;
    }
    case 0xe2: case 0xe3: {                                /* LD r32 from memory */
        if (opcode == 0xe2) {
            address = fetch(machine, 3);
        } else {
            if (fetch(machine, 1) != 0x03)                 /* (r32 + signed r8) */
                break;
            uint32_t *base = explicit_reg32(cpu, fetch(machine, 1));
            unsigned index_selector = fetch(machine, 1);
            uint32_t *index = explicit_reg32(cpu, index_selector);
            if (!base || !index)
                break;
            uint32_t offset = (*index >> ((index_selector & 3) * 8)) & 0xff;
            if (offset & 0x80)
                offset -= 0x100;
            address = *base + offset;
        }
        sub = (uint8_t)fetch(machine, 1);
        if ((sub & 0xf8) == 0x20) {
            *reg32(cpu, sub & 7u) = read_le(machine, address, 4);
            return 9;
        }
        break;
    }
    case 0xe8: case 0xe9: case 0xea: case 0xeb:             /* DEC n,r32 */
    case 0xec: case 0xed: case 0xee: case 0xef:
        sub = (uint8_t)fetch(machine, 1);
        if ((sub & 0xf8) == 0x68) {
            unsigned amount = sub & 7u;
            *reg32(cpu, opcode & 7u) -= amount ? amount : 8;
            return 2;
        }
        break;
    case 0xf0: case 0xf1: case 0xf2: {                      /* Absolute store prefix */
        unsigned bytes = opcode - 0xf0u + 1;
        address = fetch(machine, bytes);
        sub = (uint8_t)fetch(machine, 1);
        if (sub == 0) {
            gs_bus_write(machine, address, (uint8_t)fetch(machine, 1));
            return 5 + bytes;
        }
        if ((sub & 0xf8) == 0x40) {                         /* LD (nn),r8 */
            unsigned selector = current_byte(sub);
            uint32_t value = *explicit_reg32(cpu, selector);
            gs_bus_write(machine, address, (uint8_t)(value >> ((selector & 3) * 8)));
            return 4 + bytes;
        }
        if ((sub & 0xf8) == 0xb0) {                         /* RES bit,(nn) */
            uint8_t value = gs_bus_read(machine, address);
            gs_bus_write(machine, address, (uint8_t)(value & ~(1u << (sub & 7))));
            return 7 + bytes;
        }
        break;
    }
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
            machine->run.fault = (gs_guest_fault){GS_CPU_TLCS900H, pc, opcode};
        }
    }
}
