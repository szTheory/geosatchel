#include "pocket.h"

enum {
    SIGN = 0x80, ZERO = 0x40, HALF_CARRY = 0x10, PARITY = 0x04,
    OVERFLOW = 0x04, SUBTRACT = 0x02, CARRY = 0x01, RFP_SHIFT = 8
};

static uint32_t read_le(gs_machine *machine, uint32_t address, unsigned bytes)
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

static bool condition(uint16_t sr, unsigned code)
{
    bool sign = (sr & SIGN) != 0;
    bool overflow = (sr & OVERFLOW) != 0;
    bool zero = (sr & ZERO) != 0;
    bool carry = (sr & CARRY) != 0;
    const bool tests[] = {
        false, sign != overflow, zero || sign != overflow, zero || carry,
        overflow, sign, zero, carry
    };
    return tests[code & 7] != ((code & 8) != 0);
}

static unsigned jump_or_call(gs_machine *machine, unsigned sub, uint32_t address)
{
    gs_main_cpu *cpu = &machine->run.main;
    bool call = (sub & 0xf0) == 0xe0;
    if (!condition(cpu->sr, sub))
        return call ? 4 : 5;
    if (call)
        push(machine, cpu->pc, 4);
    cpu->pc = address & 0xffffff;
    return call ? 12 : 8;
}

static unsigned decrement_branch(gs_machine *machine, unsigned remaining)
{
    uint32_t displacement = fetch(machine, 1);
    if (!remaining)
        return 4;
    if (displacement >= 0x80)
        displacement -= 0x100;
    gs_main_cpu *cpu = &machine->run.main;
    cpu->pc = (cpu->pc + displacement) & 0xffffff;
    return 6;
}

static void set_a(gs_main_cpu *cpu, uint8_t value)
{
    uint32_t *xwa = reg32(cpu, 0);
    *xwa = (*xwa & UINT32_C(0xffffff00)) | value;
}

static void set_byte(gs_main_cpu *cpu, unsigned code, uint8_t value)
{
    unsigned selector = current_byte(code);
    uint32_t *reg = explicit_reg32(cpu, selector);
    unsigned shift = (selector & 3) * 8;
    *reg = (*reg & ~(UINT32_C(0xff) << shift)) | (uint32_t)value << shift;
}

static void set_word(uint32_t *reg, uint16_t value)
{
    *reg = (*reg & UINT32_C(0xffff0000)) | value;
}

static unsigned memory_address(gs_machine *machine, unsigned opcode, uint32_t *address)
{
    gs_main_cpu *cpu = &machine->run.main;
    if (opcode < 0xc0) {
        *address = *reg32(cpu, opcode & 7u);
        if (!(opcode & 8u))
            return 1;
        uint32_t displacement = fetch(machine, 1);
        *address += displacement < 0x80 ? displacement : displacement - 0x100;
        return 2;
    }
    unsigned mode = opcode & 7u;
    if (mode <= 2) {
        *address = fetch(machine, mode + 1);
        return mode + 2;
    }
    unsigned selector = fetch(machine, 1);
    if (mode == 3 && (selector == 3 || selector == 7)) {
        uint32_t *base = explicit_reg32(cpu, fetch(machine, 1));
        unsigned index_selector = fetch(machine, 1);
        uint32_t *index = explicit_reg32(cpu, index_selector);
        if (!base || !index)
            return 0;
        bool word = selector == 7;
        uint32_t modulus = word ? 0x10000 : 0x100;
        unsigned shift = (index_selector & (word ? 2u : 3u)) * 8;
        uint32_t offset = (*index >> shift) & (modulus - 1);
        *address = *base + (offset < modulus / 2 ? offset : offset - modulus);
        return 4;
    }
    uint32_t *base = explicit_reg32(cpu, selector);
    if (!base || mode > 5)
        return 0;
    *address = *base;
    if (mode == 3) {
        if ((selector & 3u) == 0)
            return 2;
        if ((selector & 3u) != 1)
            return 0;
        uint32_t displacement = fetch(machine, 2);
        *address += displacement < 0x8000 ? displacement : displacement - 0x10000;
        return 4;
    }
    unsigned shift = selector & 3u;
    if (shift == 3)
        return 0;
    if (mode == 4) {
        *base -= 1u << shift;
        *address = *base;
    } else {
        *base += 1u << shift;
    }
    return 2;
}

static unsigned transfer_block(gs_machine *machine, unsigned source_code,
                               unsigned width, unsigned sub)
{
    gs_main_cpu *cpu = &machine->run.main;
    uint32_t *source = reg32(cpu, source_code);
    uint32_t *dest = reg32(cpu, (source_code - 1u) & 7u);
    uint32_t *bc = reg32(cpu, 1);
    write_le(machine, *dest, read_le(machine, *source, width), width);
    uint32_t step = sub & 2u ? 0u - width : width;
    *source += step;
    *dest += step;
    uint16_t count = (uint16_t)(*bc - 1);
    *bc = (*bc & UINT32_C(0xffff0000)) | count;
    cpu->sr &= (uint16_t)~(HALF_CARRY | OVERFLOW | SUBTRACT);
    if (count) {
        cpu->sr |= OVERFLOW;
        if (sub & 1u) {
            cpu->pc = (cpu->pc - 2) & 0xffffff;
            return 7;
        }
    }
    return 8;
}

static unsigned compare_block(gs_machine *machine, unsigned code, unsigned width, unsigned sub)
{
    gs_main_cpu *cpu = &machine->run.main;
    uint32_t *source = reg32(cpu, code);
    uint32_t *bc = reg32(cpu, 1);
    uint32_t mask = UINT32_MAX >> (32 - 8 * width);
    uint32_t result = (*reg32(cpu, 0) - read_le(machine, *source, width)) & mask;
    *source += (sub & 2u) ? 0u - width : width;
    uint16_t count = (uint16_t)(*bc - 1);
    set_word(bc, count);
    cpu->sr &= (uint16_t)~(SIGN | ZERO | HALF_CARRY | OVERFLOW);
    cpu->sr |= (uint16_t)(((result >> (8 * (width - 1))) & SIGN) | SUBTRACT |
                          (!result ? ZERO : 0) | (count ? OVERFLOW : 0));
    if (!(sub & 1u))
        return 6;
    if (count && result) {
        cpu->pc = (cpu->pc - 2) & 0xffffff;
        return 6;
    }
    return 7;
}

static unsigned even_parity(uint32_t value)
{
    value ^= value >> 16;
    value ^= value >> 8;
    value ^= value >> 4;
    value ^= value >> 2;
    value ^= value >> 1;
    return (value & 1) ? 0 : PARITY;
}

static void test_bit(gs_main_cpu *cpu, uint32_t value, unsigned bit)
{
    bool set = (value & (UINT32_C(1) << bit)) != 0;
    cpu->sr = (uint16_t)((cpu->sr & ~(ZERO | SUBTRACT)) | HALF_CARRY | (!set ? ZERO : 0));
}

static uint32_t shift_value(gs_main_cpu *cpu, uint32_t old, unsigned width,
                            unsigned count, unsigned opcode)
{
    unsigned bits = width * 8;
    uint32_t mask = UINT32_MAX >> (32 - bits);
    bool right = (opcode & 1u) != 0;
    uint32_t result = right ? old >> count : (old << count) & mask;
    unsigned carry = count <= bits ? (old >> (right ? count - 1 : bits - count)) & CARRY : 0;
    if (opcode == 0xed && (old >> (bits - 1))) {
        result |= mask ^ (mask >> count);
        if (count > bits)
            carry = CARRY;
    }
    cpu->sr = (uint16_t)((cpu->sr & 0xff00) | carry |
        ((result >> (bits - 8)) & SIGN) | (!result ? ZERO : 0) | even_parity(result));
    return result;
}

static uint32_t add(gs_main_cpu *cpu, uint32_t lhs, uint32_t rhs,
                    unsigned carry, unsigned width)
{
    unsigned shift = 8 * (width - 1);
    uint32_t sign = UINT32_C(0x80) << shift;
    uint32_t mask = UINT32_MAX >> (32 - 8 * width);
    uint64_t sum = (uint64_t)lhs + rhs + carry;
    uint32_t result = (uint32_t)sum & mask;
    unsigned flags = (result >> shift) & SIGN;
    if (!result)
        flags |= ZERO;
    if (width < 4 && (lhs & 15) + (rhs & 15) + carry > 15)
        flags |= HALF_CARRY;
    if ((~(lhs ^ rhs) & (lhs ^ result) & sign) != 0)
        flags |= OVERFLOW;
    if (sum > mask)
        flags |= CARRY;
    cpu->sr = (uint16_t)((cpu->sr & 0xff00) | flags);
    return result;
}

static uint32_t subtract(gs_main_cpu *cpu, uint32_t lhs, uint32_t rhs, unsigned width)
{
    unsigned shift = 8 * (width - 1);
    uint32_t sign = UINT32_C(0x80) << shift;
    uint32_t result = (lhs - rhs) & (UINT32_MAX >> (32 - 8 * width));
    unsigned flags = ((result >> shift) & SIGN) | SUBTRACT;
    if (!result)
        flags |= ZERO;
    if (width < 4 && (lhs & 0xf) < (rhs & 0xf))
        flags |= HALF_CARRY;
    if (((lhs ^ rhs) & (lhs ^ result) & sign) != 0)
        flags |= OVERFLOW;
    if (lhs < rhs)
        flags |= CARRY;
    cpu->sr = (uint16_t)((cpu->sr & 0xff00) | flags);
    return result;
}

static unsigned accept_interrupt(gs_machine *machine, unsigned priority, uint32_t vector)
{
    gs_main_cpu *cpu = &machine->run.main;
    push(machine, cpu->pc, 4);
    push(machine, cpu->sr, 2);
    if (priority)
        cpu->sr = (uint16_t)((cpu->sr & 0x8fff) | ((priority + 1) << 12));
    cpu->pc = read_le(machine, vector, 4) & 0xffffff;
    cpu->halted = false;
    machine->run.trace.irq_tick = machine->run.now;
    machine->run.trace.irq_pc = cpu->pc;
    ++machine->run.trace.irq_count;
    return 18;
}

static unsigned load_from_memory(gs_machine *machine, unsigned opcode, unsigned width)
{
    uint32_t address;
    unsigned mode = memory_address(machine, opcode, &address);
    if (!mode)
        return 0;
    uint8_t sub = (uint8_t)fetch(machine, 1);
    gs_main_cpu *cpu = &machine->run.main;
    if (sub == 0x04 && width <= 2) {                        /* PUSH (mem) */
        push(machine, read_le(machine, address, width), width);
        return 6 + mode - 1u;
    }
    if (sub == 0x19 && width <= 2) {                        /* LD (nn),(mem) */
        uint32_t dest = fetch(machine, 2);
        write_le(machine, dest, read_le(machine, address, width), width);
        return 8 + mode - 1u;
    }
    if ((sub & 0xf8) == 0x20) {
        uint32_t value = read_le(machine, address, width);
        if (width == 1)
            set_byte(cpu, sub, (uint8_t)value);
        else if (width == 2)
            set_word(reg32(cpu, sub & 7u), (uint16_t)value);
        else
            *reg32(cpu, sub & 7u) = value;
        return (width == 4 ? 6 : 4) + mode - 1u;
    }
    if (width <= 2 && (sub == 0x38 || sub == 0x3a)) {      /* ADD/SUB (mem),n */
        uint32_t immediate = fetch(machine, width);
        uint32_t old = read_le(machine, address, width);
        uint32_t value = sub == 0x38 ? add(cpu, old, immediate, 0, width) :
                                     subtract(cpu, old, immediate, width);
        write_le(machine, address, value, width);
        return 6 + width + mode - 1u;
    }
    if (width <= 2 && (sub & 0xfc) == 0x3c) {
        unsigned immediate = fetch(machine, width);
        unsigned old = read_le(machine, address, width);
        unsigned value;
        unsigned flags = 0;
        switch (sub) {
        case 0x3c: value = old & immediate; flags = HALF_CARRY; break;
        case 0x3d: value = old ^ immediate; break;
        case 0x3e: value = old | immediate; break;
        default:
            subtract(cpu, old, immediate, width);
            return 4 + width + mode - 1u;
        }
        write_le(machine, address, value, width);
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | flags | ((value >> (8 * (width - 1))) & SIGN) |
                             (!value ? ZERO : 0) | even_parity(value));
        return 6 + width + mode - 1u;
    }
    if (width <= 2 && (sub & 0xf8) == 0x30) {              /* EX (mem),r8/r16 */
        uint32_t old = read_le(machine, address, width);
        if (width == 1) {
            unsigned selector = current_byte(sub);
            uint32_t value = *explicit_reg32(cpu, selector) >> ((selector & 3u) * 8);
            gs_bus_write(machine, address, (uint8_t)value);
            set_byte(cpu, sub, (uint8_t)old);
        } else {
            uint32_t *reg = reg32(cpu, sub & 7u);
            write_le(machine, address, *reg, 2);
            set_word(reg, (uint16_t)old);
        }
        return 6 + mode - 1u;
    }
    if (width == 1 && (sub & 0xf8) == 0x40) {               /* MUL r16,(mem) */
        uint32_t *dest = reg32(cpu, (sub >> 1) & 3u);
        set_word(dest, (uint16_t)((*dest & 0xff) * gs_bus_read(machine, address)));
        return 13 + mode - 1u;
    }
    if (width == 2 && (sub & 0xf0) == 0x40) {               /* MUL/MULS r32,(mem) */
        uint32_t *dest = reg32(cpu, sub & 7u);
        uint32_t lhs = (uint16_t)*dest;
        uint32_t rhs = read_le(machine, address, 2);
        bool signed_product = (sub & 8u) != 0;
        if (signed_product) {
            lhs = lhs < 0x8000 ? lhs : lhs - 0x10000;
            rhs = rhs < 0x8000 ? rhs : rhs - 0x10000;
        }
        *dest = lhs * rhs;
        return (signed_product ? 14 : 16) + mode - 1u;
    }
    if (width <= 2 && (sub & 0xf0) == 0x60) {              /* INC/DEC n,(mem) */
        unsigned amount = sub & 7u;
        unsigned step = amount ? amount : 8;
        uint16_t carry = cpu->sr & CARRY;
        uint32_t lhs = read_le(machine, address, width);
        uint32_t value = sub & 8u ? subtract(cpu, lhs, step, width) : add(cpu, lhs, step, 0, width);
        cpu->sr = (uint16_t)((cpu->sr & ~CARRY) | carry);
        write_le(machine, address, value, width);
        return 6 + mode - 1u;
    }
    if (width <= 2 && sub >= 0x7c && sub <= 0x7f) {        /* SLA/SRA/SLL/SRL (mem) */
        uint32_t old = read_le(machine, address, width);
        write_le(machine, address, shift_value(cpu, old, width, 1, sub + 0x70u), width);
        return 6 + mode - 1u;
    }
    if (width <= 2 && sub >= 0x78 && sub <= 0x7b) {        /* RLC/RRC/RL/RR (mem) */
        unsigned bits = 8 * width;
        uint32_t old = read_le(machine, address, width);
        bool right = (sub & 1u) != 0;
        unsigned carry = (old >> (right ? 0 : bits - 1)) & CARRY;
        uint32_t incoming = sub & 2u ? cpu->sr & CARRY : carry;
        uint32_t value = right ? (old >> 1) | (incoming << (bits - 1)) :
                         ((old << 1) | incoming) & (UINT32_MAX >> (32 - bits));
        write_le(machine, address, value, width);
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | ((value >> (bits - 8)) & SIGN) |
                             carry | (!value ? ZERO : 0) | even_parity(value));
        return 6 + mode - 1u;
    }
    if (sub >= 0x80 && (sub & 0xf0) != 0xb0) {
        unsigned selector = width == 1 ? current_byte(sub) : 0;
        uint32_t *reg = width == 1 ? explicit_reg32(cpu, selector) : reg32(cpu, sub & 7u);
        unsigned shift = (selector & 3u) * 8;
        uint32_t mask = UINT32_MAX >> (32 - 8 * width);
        unsigned operation = sub & 0xf0;
        bool to_memory = (sub & 8u) != 0;
        uint32_t reg_value = (*reg >> shift) & mask;
        uint32_t mem_value = read_le(machine, address, width);
        uint32_t lhs = to_memory ? mem_value : reg_value;
        uint32_t rhs = to_memory ? reg_value : mem_value;
        unsigned cost = width == 4 ? 6 : 4;
        uint32_t value;
        switch (operation) {
        case 0x80: value = add(cpu, lhs, rhs, 0, width); break;
        case 0x90: value = add(cpu, lhs, rhs, cpu->sr & CARRY, width); break;
        case 0xa0: value = subtract(cpu, lhs, rhs, width); break;
        case 0xf0: subtract(cpu, lhs, rhs, width); return cost + mode - 1u;
        default:
            value = operation == 0xc0 ? lhs & rhs : operation == 0xd0 ? lhs ^ rhs : lhs | rhs;
            cpu->sr = (uint16_t)((cpu->sr & 0xff00) | ((value >> (8 * (width - 1))) & SIGN) |
                (!value ? ZERO : 0) | (operation == 0xc0 ? HALF_CARRY : 0) |
                (width < 4 ? even_parity(value) : 0));
            break;
        }
        if (to_memory) {
            write_le(machine, address, value, width);
            cost += width;
            if (width == 1)
                ++cost;
        } else {
            *reg = (*reg & ~(mask << shift)) | value << shift;
        }
        return cost + mode - 1u;
    }
    if (opcode < 0xa0 && !(opcode & 8u) && (sub & 0xfc) == 0x10 &&
        ((opcode & 7u) == 3 || (opcode & 7u) == 5))
        return transfer_block(machine, opcode & 7u, width, sub);
    if (opcode < 0xa0 && !(opcode & 8u) && (sub & 0xfc) == 0x14)
        return compare_block(machine, opcode & 7u, width, sub);
    return 0;
}

static unsigned store_to_memory(gs_machine *machine, unsigned opcode)
{
    gs_main_cpu *cpu = &machine->run.main;
    uint32_t address;
    unsigned mode = memory_address(machine, opcode, &address);
    if (!mode)
        return 0;
    unsigned sub = fetch(machine, 1);
    if (sub == 0 || sub == 2) {                            /* LD (mem),immediate */
        unsigned width = 1 + sub / 2;
        write_le(machine, address, fetch(machine, width), width);
        return 5 + mode - 1u + (width == 2);
    }
    if (sub == 0x14 || sub == 0x16) {                      /* LD (mem),(nn) */
        unsigned width = 1 + (sub & 2u) / 2;
        uint32_t source = fetch(machine, 2);
        write_le(machine, address, read_le(machine, source, width), width);
        return 8 + mode - 1u;
    }
    switch (sub & 0xf8) {
    case 0x20:                                             /* LDA r16,(mem) */
        set_word(reg32(cpu, sub & 7u), (uint16_t)address);
        return 4 + mode - 1u;
    case 0x30:                                             /* LDA r32,(mem) */
        *reg32(cpu, sub & 7u) = address;
        return 4 + mode - 1u;
    case 0x40: {                                           /* LD (mem),r8 */
        unsigned selector = current_byte(sub);
        uint32_t value = *explicit_reg32(cpu, selector);
        gs_bus_write(machine, address, (uint8_t)(value >> ((selector & 3) * 8)));
        return 4 + mode - 1u;
    }
    case 0x50:                                             /* LD (mem),r16 */
        write_le(machine, address, *reg32(cpu, sub & 7u), 2);
        return 4 + mode - 1u;
    case 0x60:                                             /* LD (mem),r32 */
        write_le(machine, address, *reg32(cpu, sub & 7u), 4);
        return 6 + mode - 1u;
    case 0xb0: {                                           /* RES bit,(mem) */
        uint8_t value = gs_bus_read(machine, address);
        gs_bus_write(machine, address, (uint8_t)(value & ~(1u << (sub & 7))));
        return 7 + mode - 1u;
    }
    case 0xb8: case 0xc0: {                                /* SET/CHG bit,(mem) */
        uint8_t value = gs_bus_read(machine, address);
        unsigned bit = 1u << (sub & 7u);
        value = (uint8_t)((sub & 8u) ? value | bit : value ^ bit);
        gs_bus_write(machine, address, value);
        return 7 + mode - 1u;
    }
    case 0xc8: {                                           /* BIT bit,(mem) */
        test_bit(cpu, gs_bus_read(machine, address), sub & 7u);
        return 6 + mode - 1u;
    }
    default:
        if ((sub & 0xf0) == 0xd0 || (sub & 0xf0) == 0xe0)
            return jump_or_call(machine, sub, address) + mode - 1u;
        if ((sub & 0xf0) == 0xf0) {                        /* RET cc */
            if (!condition(cpu->sr, sub))
                return 4 + mode - 1u;
            cpu->pc = pop(machine, 4) & 0xffffff;
            return 12 + mode - 1u;
        }
        return 0;
    }
}

static unsigned execute_byte_register(gs_machine *machine, unsigned opcode)
{
    gs_main_cpu *cpu = &machine->run.main;
    unsigned selector = opcode == 0xc7 ? fetch(machine, 1) : current_byte(opcode);
    uint8_t sub = (uint8_t)fetch(machine, 1);
    uint32_t *reg = explicit_reg32(cpu, selector);
    if (!reg)
    return 0;
    unsigned shift = (selector & 3) * 8;
    unsigned value;
    unsigned cycles = 2;
    if (sub == 0x04) {                                  /* PUSH r8 */
        --cpu->sp;
        gs_bus_write(machine, cpu->sp, (uint8_t)(*reg >> shift));
        return 4 + (opcode == 0xc7);
    }
    if (sub == 0x05) {                                  /* POP r8 */
        uint8_t loaded = gs_bus_read(machine, cpu->sp);
        *reg = (*reg & ~(UINT32_C(0xff) << shift)) | (uint32_t)loaded << shift;
        ++cpu->sp;
        return 5 + (opcode == 0xc7);
    }
    if (sub == 0x08 || sub == 0x09) {                   /* MUL/MULS r16,n */
        unsigned word_shift = shift & 16u;
        int32_t lhs = (int32_t)((*reg >> word_shift) & 0xff);
        int32_t rhs = (int32_t)fetch(machine, 1);
        if (sub == 0x09) {
            lhs = lhs < 0x80 ? lhs : lhs - 0x100;
            rhs = rhs < 0x80 ? rhs : rhs - 0x100;
        }
        uint32_t product = (uint16_t)(lhs * rhs);
        *reg = (*reg & ~(UINT32_C(0xffff) << word_shift)) | (product << word_shift);
        return (sub == 0x08 ? 12 : 10) + (opcode == 0xc7);
    }
    if (sub == 0x0a) {                                  /* DIV r16,n */
        unsigned word_shift = shift & 16u;
        unsigned dividend = (uint16_t)(*reg >> word_shift);
        unsigned divisor = fetch(machine, 1);
        unsigned quotient, remainder;
        if (!divisor) {
            quotient = (dividend >> 8) ^ 0xffu;
            remainder = dividend & 0xffu;
        } else if (dividend >= 512u * divisor) {
            /* The 8-bit divider uses a complementary range on a wide overflow. */
            unsigned residual = dividend - 512u * divisor;
            unsigned range = 256u - divisor;
            quotient = 511u - residual / range;
            remainder = divisor + residual % range;
        } else {
            quotient = dividend / divisor;
            remainder = dividend % divisor;
        }
        cpu->sr = (uint16_t)((cpu->sr & ~OVERFLOW) |
                    ((!divisor || quotient > 0xff) ? OVERFLOW : 0));
        uint32_t packed = (remainder << 8) | (quotient & 0xffu);
        *reg = (*reg & ~(UINT32_C(0xffff) << word_shift)) | (packed << word_shift);
        return 15 + (opcode == 0xc7);
    }
    if (sub == 0x0b) {                                  /* DIVS r16,n */
        unsigned word_shift = shift & 16u;
        unsigned dividend_bits = (*reg >> word_shift) & 0xffffu;
        unsigned divisor_bits = fetch(machine, 1);
        int32_t dividend = (int32_t)dividend_bits;
        int32_t divisor = (int32_t)divisor_bits;
        if (dividend_bits & 0x8000u)
            dividend -= 0x10000;
        if (divisor_bits & 0x80u)
            divisor -= 0x100;
        uint32_t packed;
        cpu->sr &= (uint16_t)~OVERFLOW;
        if (!divisor) {
            cpu->sr |= OVERFLOW;
            packed = ((dividend_bits & 0xffu) << 8) | ((dividend_bits >> 8) ^ 0xffu);
        } else {
            int32_t quotient = dividend / divisor;
            if (quotient < INT8_MIN || quotient > INT8_MAX)
                cpu->sr |= OVERFLOW;
            packed = (uint8_t)quotient | (uint32_t)(uint8_t)(dividend % divisor) << 8;
        }
        *reg = (*reg & ~(UINT32_C(0xffff) << word_shift)) | (packed << word_shift);
        return 18 + (opcode == 0xc7);
    }
    if ((sub & 0xf8) == 0x40) {                         /* MUL current r16,r8 */
        uint32_t *dest = reg32(cpu, (sub >> 1) & 3u);
        uint32_t rhs = (*reg >> shift) & 0xff;
        set_word(dest, (uint16_t)((*dest & 0xff) * rhs));
        return 11 + (opcode == 0xc7);
    }
    if (sub == 0x33) {                                  /* BIT n,r8 */
        unsigned bit = fetch(machine, 1) & 7u;
        test_bit(cpu, *reg >> shift, bit);
        return 3 + (opcode == 0xc7);
    }
    if (sub == 0x30 || sub == 0x31) {                   /* RES/SET n,r8 */
        uint32_t bit = UINT32_C(1) << (shift + (fetch(machine, 1) & 7u));
        *reg = sub == 0x30 ? *reg & ~bit : *reg | bit;
        return 3 + (opcode == 0xc7);
    }
    if ((sub & 0xf8) == 0x88) {                        /* LD current r8,r8 */
        set_byte(cpu, sub, (uint8_t)(*reg >> shift));
        return 2 + (opcode == 0xc7);
    }
    if ((sub & 0xf8) == 0x98) {                        /* LD r8,current r8 */
        unsigned source = current_byte(sub);
        uint32_t rhs = *explicit_reg32(cpu, source);
        value = (rhs >> ((source & 3u) * 8)) & 0xff;
        *reg = (*reg & ~(UINT32_C(0xff) << shift)) | (uint32_t)value << shift;
        return 2 + (opcode == 0xc7);
    }
    if ((sub & 0xf8) == 0xb8) {                        /* EX current r8,r8 */
        unsigned dest = current_byte(sub);
        unsigned dest_shift = (dest & 3u) * 8;
        uint32_t *current = explicit_reg32(cpu, dest);
        uint32_t lhs = (*current >> dest_shift) & 0xffu;
        uint8_t rhs = (uint8_t)(*reg >> shift);
        set_byte(cpu, sub, rhs);
        *reg = (*reg & ~(UINT32_C(0xff) << shift)) | (lhs << shift);
        return 3 + (opcode == 0xc7);
    }
    if (sub >= 0xc0 && sub <= 0xe7 && !(sub & 8u)) {    /* AND/XOR/OR */
        unsigned dest = current_byte(sub);
        uint8_t lhs = (uint8_t)(*explicit_reg32(cpu, dest) >> ((dest & 3u) * 8));
        uint8_t rhs = (uint8_t)(*reg >> shift);
        uint8_t result = (uint8_t)((sub & 0x20) ? lhs | rhs : (sub & 0x10) ? lhs ^ rhs : lhs & rhs);
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | (((sub & 0xf0) == 0xc0) ? HALF_CARRY : 0) |
                             (result & SIGN) |
                             (!result ? ZERO : 0) | even_parity(result));
        set_byte(cpu, sub, result);
        return 2 + (opcode == 0xc7);
    }
    if ((sub & 0xf0) == 0x60) {                         /* INC/DEC n,r8 */
        unsigned amount = sub & 7u;
        unsigned step = amount ? amount : 8;
        uint16_t carry = cpu->sr & CARRY;
        unsigned lhs = (*reg >> shift) & 0xff;
        value = sub & 8u ? subtract(cpu, lhs, step, 1) : add(cpu, lhs, step, 0, 1);
        cpu->sr = (uint16_t)((cpu->sr & ~CARRY) | carry);
        *reg = (*reg & ~(UINT32_C(0xff) << shift)) | (uint32_t)value << shift;
        return 2 + (opcode == 0xc7);
    }
    if (sub == 0x1c) {                                  /* DJNZ r8,d8 */
        uint32_t mask = UINT32_C(0xff) << shift;
        uint8_t remaining = (uint8_t)((*reg >> shift) - 1);
        *reg = (*reg & ~mask) | (uint32_t)remaining << shift;
        return decrement_branch(machine, remaining) + (opcode == 0xc7);
    }
    if ((sub & 0xf8) == 0xd8) {                        /* CP r8,3-bit immediate */
        subtract(cpu, (*reg >> shift) & 0xff, sub & 7, 1);
        return 2;
    }
    if ((sub & 0xf8) == 0xf0) {                         /* CP current r8,r8 */
        unsigned dest = current_byte(sub);
        uint8_t lhs = (uint8_t)(*explicit_reg32(cpu, dest) >> ((dest & 3u) * 8));
        subtract(cpu, lhs, (uint8_t)(*reg >> shift), 1);
        return 2 + (opcode == 0xc7);
    }
    if (sub == 0xcf) {                                  /* CP r8,n */
        subtract(cpu, (*reg >> shift) & 0xff, fetch(machine, 1), 1);
        return 3 + (opcode == 0xc7);
    }
    if ((sub & 0xf8) == 0x80 || (sub & 0xf8) == 0xa0) { /* ADD/SUB */
        unsigned dest = current_byte(sub);
        uint32_t *destination = explicit_reg32(cpu, dest);
        unsigned dest_shift = (dest & 3) * 8;
        unsigned lhs = (*destination >> dest_shift) & 0xff;
        unsigned rhs = (*reg >> shift) & 0xff;
        uint32_t result = (sub & 0x20) ? subtract(cpu, lhs, rhs, 1) :
                          add(cpu, lhs, rhs, 0, 1);
        *destination = (*destination & ~(UINT32_C(0xff) << dest_shift)) |
                       (uint32_t)result << dest_shift;
        return 2;
    }
    if (sub == 0x06) {                                  /* CPL r8 */
        value = (uint8_t)~(*reg >> shift);
        cpu->sr |= HALF_CARRY | SUBTRACT;
    } else if (sub == 0x07) {                           /* NEG r8 */
        value = subtract(cpu, 0, (*reg >> shift) & 0xff, 1);
    } else if ((sub & 0xf0) == 0x70) {                 /* SCC cc,r8 */
        value = condition(cpu->sr, sub);
        cycles = 2 + (opcode == 0xc7);
    } else if (sub == 0x10) {                           /* DAA r8 */
        uint8_t old = (uint8_t)(*reg >> shift);
        bool negative = (cpu->sr & SUBTRACT) != 0;
        bool carry = (cpu->sr & CARRY) || (!negative && old > 0x99);
        bool adjust_low = (cpu->sr & HALF_CARRY) || (!negative && (old & 15) > 9);
        unsigned adjustment = (carry ? 0x60u : 0) + (adjust_low ? 6u : 0);
        value = (uint8_t)(negative ? old - adjustment : old + adjustment);
        cpu->sr = (uint16_t)((cpu->sr & ~(SIGN | ZERO | HALF_CARRY | PARITY | CARRY)) |
                             (value & SIGN) | (!value ? ZERO : 0) |
                             ((old ^ value) & HALF_CARRY) | even_parity(value) |
                             (carry ? CARRY : 0));
        cycles = 4 + (opcode == 0xc7);
    } else if (sub >= 0xec && sub <= 0xef) {            /* SLA/SRA/SLL/SRL */
        unsigned count = fetch(machine, 1) & 15u;
        if (!count)
            count = 16;
        value = shift_value(cpu, (uint8_t)(*reg >> shift), 1, count, sub);
        cycles = 3 + count / 4;
    } else if (sub == 0xc8 || sub == 0xca) {            /* ADD/SUB r8,n */
        unsigned lhs = (*reg >> shift) & 0xff;
        unsigned rhs = fetch(machine, 1);
        value = sub == 0xc8 ? add(cpu, lhs, rhs, 0, 1) : subtract(cpu, lhs, rhs, 1);
        cycles = 3;
    } else if (sub >= 0xcc && sub <= 0xce) {             /* AND/XOR/OR r8,n */
        unsigned lhs = (*reg >> shift) & 0xff;
        unsigned rhs = fetch(machine, 1);
        value = sub == 0xcc ? lhs & rhs : sub == 0xcd ? lhs ^ rhs : lhs | rhs;
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | (sub == 0xcc ? HALF_CARRY : 0) |
                  (value & SIGN) | (!value ? ZERO : 0) | even_parity(value));
        cycles = 3;
    } else if (sub == 0x03) {                           /* LD r8,8-bit immediate */
        value = fetch(machine, 1);
        cycles = 3;
    } else if ((sub & 0xf8) == 0xa8) {                 /* LD r8,3-bit immediate */
        value = sub & 7u;
    } else {
    return 0;
    }
    *reg = (*reg & ~(UINT32_C(0xff) << shift)) | (uint32_t)value << shift;
    return cycles;
}

static uint32_t divide_signed_word(gs_main_cpu *cpu, uint32_t dividend_bits,
                                   uint16_t divisor_bits)
{
    int64_t dividend = dividend_bits;
    int32_t divisor = divisor_bits;
    if (dividend > INT32_MAX)
        dividend -= INT64_C(0x100000000);
    if (divisor > INT16_MAX)
        divisor -= 0x10000;
    cpu->sr &= (uint16_t)~OVERFLOW;
    if (!divisor) {
        cpu->sr |= OVERFLOW;
        return (dividend_bits << 16) | ((dividend_bits >> 16) ^ 0xffff);
    }
    int64_t quotient = dividend / divisor;
    if (quotient < INT16_MIN || quotient > INT16_MAX)
        cpu->sr |= OVERFLOW;
    return (uint16_t)quotient | (uint32_t)(uint16_t)(dividend % divisor) << 16;
}

static unsigned execute_word_register(gs_machine *machine, unsigned opcode)
{
    gs_main_cpu *cpu = &machine->run.main;
    unsigned selector = opcode == 0xd7 ? fetch(machine, 1) : 0;
    uint8_t sub = (uint8_t)fetch(machine, 1);
    uint32_t *reg = opcode == 0xd7 ? explicit_reg32(cpu, selector) : reg32(cpu, opcode & 7u);
    if (!reg)
    return 0;
    unsigned shift = (selector & 2u) * 8;
    uint16_t value;
    unsigned cycles = 2;
    if ((sub & 0xf8) == 0x58) {                         /* DIVS current r32,r16 */
        uint32_t *dest = reg32(cpu, sub & 7u);
        *dest = divide_signed_word(cpu, *dest, (uint16_t)(*reg >> shift));
        return 26 + (opcode == 0xd7);
    }
    if (sub == 0x0b) {                                  /* DIVS r32,nn */
        uint16_t divisor = (uint16_t)fetch(machine, 2);
        *reg = divide_signed_word(cpu, *reg, divisor);
        return 26 + (opcode == 0xd7);
    }
    if (sub == 0x04) {                                  /* PUSH r16 */
        cpu->sp -= 2;
        write_le(machine, cpu->sp, *reg >> shift, 2);
        return 4 + (opcode == 0xd7);
    }
    if (sub == 0x05) {                                  /* POP r16 */
        uint16_t loaded = (uint16_t)read_le(machine, cpu->sp, 2);
        *reg = (*reg & ~(UINT32_C(0xffff) << shift)) | (uint32_t)loaded << shift;
        cpu->sp += 2;
        return 5 + (opcode == 0xd7);
    }
    if (sub == 0x1c) {                                  /* DJNZ r16,d8 */
        uint16_t remaining = (uint16_t)((*reg >> shift) - 1);
        *reg = (*reg & ~(UINT32_C(0xffff) << shift)) | (uint32_t)remaining << shift;
        return decrement_branch(machine, remaining) + (opcode == 0xd7);
    }
    if (sub == 0x24) {                                  /* STCF n,r16 */
        uint32_t mask = UINT32_C(1) << (shift + (fetch(machine, 1) & 15u));
        *reg = (cpu->sr & CARRY) ? *reg | mask : *reg & ~mask;
        return 3 + (opcode == 0xd7);
    }
    if (sub == 0x33) {                                  /* BIT n,r16 */
        unsigned bit = fetch(machine, 1) & 15u;
        test_bit(cpu, *reg >> shift, bit);
        return 3 + (opcode == 0xd7);
    }
    if (sub == 0x08 || sub == 0x09) {                   /* MUL/MULS r32,nn */
        unsigned immediate = fetch(machine, 2);
        uint32_t lhs = *reg & 0xffff;
        if (sub == 0x09) {
            lhs = lhs < 0x8000 ? lhs : lhs - 0x10000;
            immediate = immediate < 0x8000 ? immediate : immediate - 0x10000;
        }
        *reg = lhs * immediate;
        return (sub == 0x08 ? 15 : 13) + (opcode == 0xd7);
    }
    if (sub == 0x0a || (sub & 0xf8) == 0x50) {          /* DIV r32,nn or DIV current r32,r16 */
        unsigned divisor = sub == 0x0a ? fetch(machine, 2) : (uint16_t)(*reg >> shift);
        uint32_t *dest = sub == 0x0a ? reg : reg32(cpu, sub & 7u);
        uint32_t dividend = *dest;
        cpu->sr &= (uint16_t)~OVERFLOW;
        if (divisor) {
            uint32_t quotient = dividend / divisor;
            if (quotient > 0xffff)
                cpu->sr |= OVERFLOW;
            *dest = (quotient & 0xffff) | (dividend % divisor) << 16;
        } else {
            cpu->sr |= OVERFLOW;
            *dest = (dividend << 16) | ((dividend >> 16) ^ 0xffff);
        }
        return 23 + (opcode == 0xd7);
    }
    if ((sub & 0xf8) == 0xd8 || sub == 0xcf) {          /* CP r16,immediate */
        unsigned immediate = sub == 0xcf ? fetch(machine, 2) : sub & 7u;
        subtract(cpu, (*reg >> shift) & 0xffff, immediate, 2);
        return (sub == 0xcf ? 4 : 2) + (opcode == 0xd7);
    }
    if ((sub & 0xf8) == 0xf0) {                         /* CP current r16,r16 */
        subtract(cpu, (uint16_t)*reg32(cpu, sub & 7u), (uint16_t)(*reg >> shift), 2);
        return 2 + (opcode == 0xd7);
    }
    if ((sub & 0xf0) == 0x60) {                        /* INC/DEC n,r16 */
        unsigned amount = sub & 7u;
        unsigned step = amount ? amount : 8;
        if (sub & 8u)
            step = 0u - step;
        value = (uint16_t)((*reg >> shift) + step);
    } else if ((sub & 0xf8) == 0xa8) {                 /* LD r16,3-bit immediate */
        value = sub & 7u;
    } else if ((sub & 0xf8) == 0x88) {                 /* LD current r16,r16 */
        set_word(reg32(cpu, sub & 7u), (uint16_t)(*reg >> shift));
        return 2 + (opcode == 0xd7);
    } else if ((sub & 0xf8) == 0x98) {                 /* LD r16,current r16 */
        value = (uint16_t)*reg32(cpu, sub & 7u);
        cycles += opcode == 0xd7;
    } else if ((sub & 0xf8) == 0x80 || (sub & 0xf8) == 0xa0) { /* ADD/SUB */
        uint32_t *dest = reg32(cpu, sub & 7u);
        uint16_t lhs = (uint16_t)*dest, rhs = (uint16_t)(*reg >> shift);
        uint32_t result = (sub & 0x20) ? subtract(cpu, lhs, rhs, 2) :
                          add(cpu, lhs, rhs, 0, 2);
        set_word(dest, (uint16_t)result);
        return 2 + (opcode == 0xd7);
    } else if (sub == 0x03) {                           /* LD r16,16-bit immediate */
        value = (uint16_t)fetch(machine, 2);
        cycles = 4;
    } else if (sub == 0x2e || sub == 0x2f) {             /* LDC DMACn,r16 or reverse */
        unsigned control = fetch(machine, 1);
        if ((control & 0xf3) != 0x20)
    return 0;
        uint16_t *count = &cpu->dma_count[(control >> 2) & 3u];
        if (sub == 0x2e) {
            *count = (uint16_t)(*reg >> shift);
            return 3 + (opcode == 0xd7);
        }
        value = *count;
        cycles = 3 + (opcode == 0xd7);
    } else if ((sub & 0xf8) == 0xc0 || (sub & 0xf8) == 0xd0 ||
               (sub & 0xf8) == 0xe0) {                /* AND/XOR/OR */
        uint32_t *destination = reg32(cpu, sub & 7u);
        uint16_t lhs = (uint16_t)*destination, rhs = (uint16_t)(*reg >> shift);
        bool is_and = (sub & 0xf8) == 0xc0;
        uint16_t result = is_and ? lhs & rhs : (sub & 0x20) ? lhs | rhs : lhs ^ rhs;
        set_word(destination, result);
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | (is_and ? HALF_CARRY : 0) |
                             ((result >> 8) & SIGN) |
                             (!result ? ZERO : 0) | even_parity(result));
        return 2 + (opcode == 0xd7);
    } else if (sub >= 0xcc && sub <= 0xce) {            /* AND/XOR/OR r16,nn */
        uint16_t lhs = (uint16_t)(*reg >> shift), rhs = (uint16_t)fetch(machine, 2);
        value = (uint16_t)(sub == 0xcc ? lhs & rhs : sub == 0xcd ? lhs ^ rhs : lhs | rhs);
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | (sub == 0xcc ? HALF_CARRY : 0) |
                  ((value >> 8) & SIGN) | (!value ? ZERO : 0) | even_parity(value));
        cycles = 4;
    } else if (sub == 0xc8 || sub == 0xca) {             /* ADD/SUB r16,nn */
        uint16_t immediate = (uint16_t)fetch(machine, 2);
        uint16_t lhs = (uint16_t)(*reg >> shift);
        value = (uint16_t)(sub == 0xc8 ? add(cpu, lhs, immediate, 0, 2) :
                           subtract(cpu, lhs, immediate, 2));
        cycles = 4;
    } else if (sub == 0x06) {                           /* CPL r16 */
        value = (uint16_t)~(*reg >> shift);
        cpu->sr |= HALF_CARRY | SUBTRACT;
    } else if (sub == 0x07) {                           /* NEG r16 */
        value = (uint16_t)(*reg >> shift);
        subtract(cpu, 0, value, 2);
        value = (uint16_t)(0u - value);
    } else if (sub == 0x12) {                           /* EXTZ r16 */
        value = (uint8_t)(*reg >> shift);
        cycles = 3;
    } else if (sub == 0x13) {                           /* EXTS r16 */
        value = (uint8_t)(*reg >> shift);
        if (value & 0x80)
            value |= 0xff00;
        cycles = 3;
    } else if ((sub & 0xf0) == 0x70) {                 /* SCC cc,r16 */
        value = condition(cpu->sr, sub);
    } else if ((sub & 0xeeu) == 0xe8u) {               /* RLC/RRC r16,n/A */
        unsigned count = ((sub & 0x10u) ? *reg32(cpu, 0) : fetch(machine, 1)) & 15u;
        if (!count)
            count = 16;
        uint16_t old = (uint16_t)(*reg >> shift);
        bool right = (sub & 1u) != 0;
        unsigned right_count = right ? count : 16 - count;
        value = (uint16_t)((old >> right_count) | ((uint32_t)old << (16 - right_count)));
        unsigned carry = (old >> (right ? count - 1 : 16 - count)) & CARRY;
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | ((value >> 8) & SIGN) |
                             carry | (!value ? ZERO : 0) | even_parity(value));
        cycles = 3 + count / 4 + (opcode == 0xd7);
    } else if (sub >= 0xec && sub <= 0xef) {            /* SLA/SRA/SLL/SRL */
        unsigned count = fetch(machine, 1) & 15u;
        if (!count)
            count = 16;
        value = (uint16_t)shift_value(cpu, (uint16_t)(*reg >> shift), 2, count, sub);
        cycles = 3 + count / 4;
    } else {
    return 0;
    }
    *reg = (*reg & ~(UINT32_C(0xffff) << shift)) | (uint32_t)value << shift;
    return cycles;
}

static unsigned execute_long_register(gs_machine *machine, unsigned opcode)
{
    gs_main_cpu *cpu = &machine->run.main;
    unsigned extra = opcode == 0xe7;
    unsigned selector = extra ? fetch(machine, 1) : 0;
    uint32_t *reg = extra ? explicit_reg32(cpu, selector) : reg32(cpu, opcode & 7u);
    if (!reg)
    return 0;
    uint8_t sub = (uint8_t)fetch(machine, 1);
    if (sub == 0x03) {                                  /* LD r32,nnnn */
        *reg = fetch(machine, 4);
        return 6 + extra;
    }
    if (sub == 0x04) {                                  /* PUSH r32 */
        cpu->sp -= 4;
        write_le(machine, cpu->sp, *reg, 4);
        return 6 + extra;
    }
    if (sub == 0x05) {                                  /* POP r32 */
        *reg = read_le(machine, cpu->sp, 4);
        cpu->sp += 4;
        return 7 + extra;
    }
    if ((sub & 0xf8) == 0x60) {                         /* INC n,r32 */
        unsigned amount = sub & 7u;
        *reg += amount ? amount : 8;
        return 2 + extra;
    }
    if ((sub & 0xf8) == 0x68) {
        unsigned amount = sub & 7u;
        *reg -= amount ? amount : 8;
        return 2 + extra;
    }
    if ((sub & 0xf8) == 0x88) {                         /* LD current r32,r32 */
        *reg32(cpu, sub & 7u) = *reg;
        return 2 + extra;
    }
    if ((sub & 0xf8) == 0x98) {                          /* LD r32,current r32 */
        *reg = *reg32(cpu, sub & 7u);
        return 2 + extra;
    }
    if ((sub & 0xf8) == 0xa8) {                         /* LD r32,3-bit immediate */
        *reg = sub & 7u;
        return 4 + extra;
    }
    if (sub == 0x12) {                                  /* EXTZ r32 */
        *reg &= 0xffff;
        return 3 + extra;
    }
    if (sub == 0x13) {                                  /* EXTS r32 */
        uint32_t word = *reg & 0xffff;
        *reg = word < 0x8000 ? word : word | UINT32_C(0xffff0000);
        return 3 + extra;
    }
    if (sub == 0xc8 || sub == 0xca) {                   /* ADD/SUB r32,nnnn */
        uint32_t rhs = fetch(machine, 4);
        *reg = sub == 0xc8 ? add(cpu, *reg, rhs, 0, 4) : subtract(cpu, *reg, rhs, 4);
        return 6 + extra;
    }
    if ((sub & 0xf8) == 0x80 || (sub & 0xf8) == 0xa0) { /* ADD/SUB current r32,r32 */
        uint32_t *dest = reg32(cpu, sub & 7u);
        *dest = (sub & 0x20) ? subtract(cpu, *dest, *reg, 4) :
                               add(cpu, *dest, *reg, 0, 4);
        return 2 + extra;
    }
    if ((sub & 0xf8) == 0xd0 || (sub & 0xf8) == 0xe0) { /* XOR/OR */
        uint32_t *dest = reg32(cpu, sub & 7u);
        uint32_t rhs = *reg;
        *dest = (sub & 0x20) ? *dest | rhs : *dest ^ rhs;
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) |
                             ((*dest >> 24) & SIGN) | (!*dest ? ZERO : 0));
        return 2 + extra;
    }
    if (sub == 0xcc) {                                  /* AND r32,nnnn */
        *reg &= fetch(machine, 4);
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | HALF_CARRY |
                             ((*reg >> 24) & SIGN) | (!*reg ? ZERO : 0));
        return 6 + extra;
    }
    if (sub == 0xcf) {                                  /* CP r32,nnnn */
        subtract(cpu, *reg, fetch(machine, 4), 4);
        return 6 + extra;
    }
    if ((sub & 0xf8) == 0xf0) {                          /* CP current r32,r32 */
        subtract(cpu, *reg32(cpu, sub & 7u), *reg, 4);
        return 2 + extra;
    }
    if (sub >= 0xec && sub <= 0xef) {                   /* SLA/SRA/SLL/SRL r32,n */
        unsigned count = fetch(machine, 1) & 15u;
        if (!count)
            count = 16;
        *reg = shift_value(cpu, *reg, 4, count, sub);
        return 3 + count / 4 + extra;
    }
    return 0;
}

static unsigned execute(gs_machine *machine, uint8_t opcode)
{
    gs_main_cpu *cpu = &machine->run.main;
    if ((opcode & 0xe0) == 0x60) {                         /* JR/JRL cc,d8/d16 */
        unsigned bytes = 1 + ((opcode >> 4) & 1u);
        uint32_t modulus = 1u << (8 * bytes);
        uint32_t delta = fetch(machine, bytes);
        if (!condition(cpu->sr, opcode))
            return 2;
        if (delta >= modulus / 2)
            delta -= modulus;
        cpu->pc = (cpu->pc + delta) & 0xffffff;
        return 5;
    }
    if (opcode >= 0xc7 && opcode <= 0xcf)
        return execute_byte_register(machine, opcode);
    if (opcode >= 0xd7 && opcode <= 0xdf)
        return execute_word_register(machine, opcode);
    if (opcode >= 0xe7 && opcode <= 0xef)
        return execute_long_register(machine, opcode);
    uint32_t address;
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
    case 0x0a:                                             /* LDW (n),nn */
        address = fetch(machine, 1);
        write_le(machine, address, fetch(machine, 2), 2);
        return 6;
    case 0x0b: push(machine, fetch(machine, 2), 2); return 5; /* PUSH nn */
    case 0x0e:                                             /* RET */
        cpu->pc = pop(machine, 4) & 0xffffff;
        return 9;
    case 0x0f: {                                           /* RETD d16 */
        uint32_t offset = fetch(machine, 2);
        cpu->pc = pop(machine, 4) & 0xffffff;
        cpu->sp += offset < 0x8000 ? offset : offset - 0x10000;
        return 11;
    }
    case 0x10:                                             /* RCF */
        cpu->sr &= (uint16_t)~(HALF_CARRY | SUBTRACT | CARRY);
        return 2;
    case 0x11:                                             /* SCF */
        cpu->sr = (uint16_t)((cpu->sr & ~(HALF_CARRY | SUBTRACT)) | CARRY);
        return 2;
    case 0x13:                                             /* ZCF */
        cpu->sr = (uint16_t)((cpu->sr & ~(SUBTRACT | CARRY)) |
                             ((cpu->sr & ZERO) ? 0 : CARRY));
        return 2;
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
    case 0x20: case 0x21: case 0x22: case 0x23:             /* LD r8,n */
    case 0x24: case 0x25: case 0x26: case 0x27:
        set_byte(cpu, opcode, (uint8_t)fetch(machine, 1));
        return 2;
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
    case 0x48: case 0x49: case 0x4a: case 0x4b:             /* POP r16 */
    case 0x4c: case 0x4d: case 0x4e: case 0x4f: {
        uint32_t *reg = reg32(cpu, opcode & 7u);
        *reg = (*reg & UINT32_C(0xffff0000)) | read_le(machine, cpu->sp, 2);
        cpu->sp += 2;
        return 4;
    }
    case 0x58: case 0x59: case 0x5a: case 0x5b:             /* POP r32 */
    case 0x5c: case 0x5d: case 0x5e: case 0x5f:
        *reg32(cpu, opcode & 7u) = read_le(machine, cpu->sp, 4);
        cpu->sp += 4;
        return 6;
    case 0xf8: case 0xf9: case 0xfa: case 0xfb:             /* SWI n */
    case 0xfc: case 0xfd: case 0xfe: case 0xff:
        accept_interrupt(machine, 0, 0xffff00 + 4u * (opcode & 7u));
        return 19;
    }
    if ((opcode >= 0xb0 && opcode < 0xc0) || (opcode >= 0xf0 && opcode <= 0xf5))
        return store_to_memory(machine, opcode);
    if ((opcode >= 0x80 && opcode < 0xb0) ||
        (opcode >= 0xc0 && opcode < 0xf0 && (opcode & 15u) <= 5))
        return load_from_memory(machine, opcode, 1u << ((opcode >> 4) & 3u));
    return 0;
}

void gs_main_step(gs_machine *machine)
{
    gs_main_cpu *cpu = &machine->run.main;
    if (machine->run.now < cpu->next)
        return;
    if (machine->run.power_nmi_pending) {
        machine->run.power_nmi_pending = false;
        cpu->next = machine->run.now + accept_interrupt(machine, 0, 0xffff20);
        return;
    }
    unsigned priority = machine->run.io[0x71] & 7u;
    if (!machine->run.irq_pending || priority == 7)
        priority = 0;
    unsigned sound = (machine->run.io[0x71] >> 4) & 7u;
    if (!machine->run.sound_irq_pending || sound == 7)
        sound = 0;
    bool from_sound = sound > priority;
    if (from_sound)
        priority = sound;
    unsigned timer_flag = 0;
    for (unsigned timer = 0; timer < 2; ++timer) {
        unsigned shift = 4 * timer;
        unsigned control = machine->run.io[0x73] >> shift;
        unsigned level = control & 7u;
        if ((control & 8u) && level != 7 && level > priority) {
            priority = level;
            timer_flag = 8u << shift;
        }
    }
    unsigned adc = machine->run.io[0x70] >> 4 & 7u;
    if ((machine->run.io[0x70] & 0x80) && adc != 7 && adc > priority &&
        adc >= ((cpu->sr >> 12) & 7u)) {
        machine->run.io[0x70] &= (uint8_t)~0x80;
        cpu->next = machine->run.now + accept_interrupt(machine, adc, 0xffff70);
        return;
    }
    if (priority && priority >= ((cpu->sr >> 12) & 7u)) {
        uint32_t vector = 0xffff2c;
        if (timer_flag) {
            machine->run.io[0x73] &= (uint8_t)~timer_flag;
            vector = timer_flag == 8u ? 0xffff40 : 0xffff44;
        } else if (from_sound) {
            machine->run.sound_irq_pending = false;
            vector = 0xffff30;
        } else {
            machine->run.irq_pending = false;
        }
        cpu->next = machine->run.now + accept_interrupt(machine, priority, vector);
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
