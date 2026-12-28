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
    if (mode == 3 && selector == 0x13) {                   /* PC + d16 */
        uint32_t displacement = fetch(machine, 2);
        *address = cpu->pc + displacement - (displacement < 0x8000 ? 0 : 0x10000);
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

static uint32_t subtract_borrow(gs_main_cpu *cpu, uint32_t lhs, uint32_t rhs,
                                unsigned borrow, unsigned width)
{
    unsigned shift = 8 * (width - 1);
    uint32_t sign = UINT32_C(0x80) << shift;
    uint32_t result = (lhs - rhs - borrow) & (UINT32_MAX >> (32 - 8 * width));
    unsigned flags = ((result >> shift) & SIGN) | SUBTRACT;
    if (!result)
        flags |= ZERO;
    if (width < 4 && (lhs & 0xf) < (rhs & 0xf) + borrow)
        flags |= HALF_CARRY;
    if (((lhs ^ rhs) & (lhs ^ result) & sign) != 0)
        flags |= OVERFLOW;
    if (lhs < (uint64_t)rhs + borrow)
        flags |= CARRY;
    cpu->sr = (uint16_t)((cpu->sr & 0xff00) | flags);
    return result;
}

static uint32_t subtract(gs_main_cpu *cpu, uint32_t lhs, uint32_t rhs, unsigned width)
{
    return subtract_borrow(cpu, lhs, rhs, 0, width);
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

/* One operand, so a single handler serves byte, word and long forms. */
typedef struct {
    uint32_t *reg;
    unsigned shift, width;
} gs_operand;

static uint32_t width_mask(unsigned width)
{
    return UINT32_MAX >> (32 - 8 * width);
}

static uint32_t get(gs_operand operand)
{
    return (*operand.reg >> operand.shift) & width_mask(operand.width);
}

static void put(gs_operand operand, uint32_t value)
{
    uint32_t mask = width_mask(operand.width) << operand.shift;
    *operand.reg = (*operand.reg & ~mask) | ((value << operand.shift) & mask);
}

/* The current-bank register named by the low three bits of a second byte. */
static gs_operand current_register(gs_main_cpu *cpu, unsigned code, unsigned width)
{
    if (width > 1)
        return (gs_operand){reg32(cpu, code & 7u), 0, width};
    unsigned selector = current_byte(code);
    return (gs_operand){explicit_reg32(cpu, selector), (selector & 3u) * 8, 1};
}

/* MUL and DIV name a result twice as wide as their operands. */
static gs_operand double_register(gs_main_cpu *cpu, unsigned code, unsigned width)
{
    if (width == 1)
        return (gs_operand){reg32(cpu, (code >> 1) & 3u), 0, 2};
    return (gs_operand){reg32(cpu, code & 7u), 0, 4};
}

static int64_t as_signed(uint32_t value, unsigned width)
{
    uint32_t sign = UINT32_C(0x80) << (8 * (width - 1));
    return value & sign ? (int64_t)value - ((int64_t)sign << 1) : (int64_t)value;
}

static void set_flags(gs_main_cpu *cpu, unsigned mask, unsigned flags)
{
    cpu->sr = (uint16_t)((cpu->sr & ~mask) | flags);
}

static unsigned sign_zero(uint32_t value, unsigned width)
{
    return ((value >> (8 * width - 8)) & SIGN) | (!value ? ZERO : 0);
}

/* AND, XOR and OR. Parity of a long result is undefined and left clear. */
static uint32_t logic(gs_main_cpu *cpu, unsigned operation, uint32_t lhs, uint32_t rhs,
                      unsigned width)
{
    uint32_t value = operation == 4 ? lhs & rhs : operation == 5 ? lhs ^ rhs : lhs | rhs;
    set_flags(cpu, 0xff, sign_zero(value, width) | (operation == 4 ? HALF_CARRY : 0) |
                         (width < 4 ? even_parity(value) : 0));
    return value;
}

/* ADD ADC SUB SBC AND XOR OR CP, in opcode order. CP returns lhs unchanged. */
static uint32_t alu(gs_main_cpu *cpu, unsigned operation, uint32_t lhs, uint32_t rhs,
                    unsigned width)
{
    switch (operation) {
    case 0: return add(cpu, lhs, rhs, 0, width);
    case 1: return add(cpu, lhs, rhs, cpu->sr & CARRY, width);
    case 2: return subtract(cpu, lhs, rhs, width);
    case 3: return subtract_borrow(cpu, lhs, rhs, cpu->sr & CARRY, width);
    case 7: subtract(cpu, lhs, rhs, width); return lhs;
    default: return logic(cpu, operation, lhs, rhs, width);
    }
}

/* RLC RRC RL RR SLA SRA SLL SRL, in opcode order. */
static uint32_t rotate_shift(gs_main_cpu *cpu, unsigned kind, uint32_t value,
                             unsigned width, unsigned count)
{
    unsigned bits = 8 * width;
    uint32_t mask = width_mask(width);
    unsigned carry = cpu->sr & CARRY;
    bool right = (kind & 1u) != 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned out = (value >> (right ? 0 : bits - 1)) & 1u;
        unsigned in = 0;
        if (kind < 2)
            in = out;                                   /* rotate */
        else if (kind < 4)
            in = carry;                                 /* rotate through carry */
        else if (kind == 5)
            in = (value >> (bits - 1)) & 1u;            /* arithmetic right */
        value = right ? (value >> 1) | ((uint32_t)in << (bits - 1)) :
                        ((value << 1) | in) & mask;
        carry = out;
    }
    set_flags(cpu, 0xff, sign_zero(value, width) | even_parity(value) | carry);
    return value;
}

static uint32_t multiply(uint32_t lhs, uint32_t rhs, unsigned width, bool is_signed)
{
    uint64_t product = is_signed ?
        (uint64_t)(as_signed(lhs, width) * as_signed(rhs, width)) : (uint64_t)lhs * rhs;
    return (uint32_t)product & width_mask(2 * width);
}

/* Returns the packed remainder:quotient and sets only V. */
static uint32_t divide(gs_main_cpu *cpu, uint32_t dividend, uint32_t divisor,
                       unsigned width, bool is_signed)
{
    unsigned bits = 8 * width;
    uint32_t mask = width_mask(width);
    uint64_t quotient, remainder;
    bool overflow = !divisor;
    if (!divisor) {
        quotient = (dividend >> bits) ^ mask;
        remainder = dividend & mask;
    } else if (is_signed) {
        int64_t lhs = as_signed(dividend, 2 * width), rhs = as_signed(divisor, width);
        int64_t result = lhs / rhs;
        int64_t limit = (int64_t)1 << (bits - 1);
        overflow = result < -limit || result >= limit;
        quotient = (uint64_t)result;
        remainder = (uint64_t)(lhs % rhs);
    } else if (width == 1 && dividend >= 512u * divisor) {
        /* The 8-bit divider uses a complementary range on a wide overflow. */
        unsigned residual = dividend - 512u * divisor;
        unsigned range = 256u - divisor;
        quotient = 511u - residual / range;
        remainder = divisor + residual % range;
        overflow = true;
    } else {
        quotient = dividend / divisor;
        remainder = dividend % divisor;
        overflow = quotient > mask;
    }
    set_flags(cpu, OVERFLOW, overflow ? OVERFLOW : 0);
    return ((uint32_t)quotient & mask) | (((uint32_t)remainder & mask) << bits);
}

/* MUL, MULS, DIV and DIVS into a double-width register. */
static unsigned multiply_divide(gs_main_cpu *cpu, unsigned operation, gs_operand dest,
                                uint32_t rhs, unsigned width)
{
    bool is_signed = (operation & 1u) != 0;
    if (operation < 2) {
        put(dest, multiply(get(dest) & width_mask(width), rhs, width, is_signed));
        if (width == 1)
            return is_signed ? 10 : 11;
        return is_signed ? 13 : 15;
    }
    put(dest, divide(cpu, get(dest), rhs, width, is_signed));
    if (width == 1)
        return is_signed ? 18 : 15;
    return is_signed ? 26 : 23;
}

/* ANDCF ORCF XORCF LDCF STCF, in opcode order. Returns the new value. */
static uint32_t carry_bit(gs_main_cpu *cpu, unsigned operation, uint32_t value, unsigned bit)
{
    unsigned set = (value >> bit) & 1u;
    unsigned carry = cpu->sr & CARRY;
    switch (operation) {
    case 0: set_flags(cpu, CARRY, carry & set); break;
    case 1: set_flags(cpu, CARRY, carry | set); break;
    case 2: set_flags(cpu, CARRY, carry ^ set); break;
    case 3: set_flags(cpu, CARRY, set); break;
    default:
        return carry ? value | (UINT32_C(1) << bit) : value & ~(UINT32_C(1) << bit);
    }
    return value;
}

static uint32_t *dma_register(gs_main_cpu *cpu, unsigned code, unsigned width)
{
    unsigned channel = (code >> 2) & 3u;
    if (width == 4 && (code & 0xf3u) == 0x00)
        return &cpu->dma_source[channel];
    if (width == 4 && (code & 0xf3u) == 0x10)
        return &cpu->dma_dest[channel];
    if (width == 2 && (code & 0xf3u) == 0x20)
        return &cpu->dma_count[channel];
    if (width == 1 && (code & 0xf3u) == 0x22)
        return &cpu->dma_mode[channel];
    if (width == 2 && code == 0x3c)
        return &cpu->interrupt_nesting;
    return NULL;
}

/* First byte C7-CF, D7-DF or E7-EF: the operand is a register. */
static unsigned execute_register(gs_machine *machine, unsigned opcode)
{
    gs_main_cpu *cpu = &machine->run.main;
    unsigned width = 1u << ((opcode >> 4) - 0xcu);
    bool extended = (opcode & 0x0fu) == 7;
    unsigned x = extended;
    unsigned selector = extended ? fetch(machine, 1) :
                        width == 1 ? current_byte(opcode) : 0;
    unsigned sub = fetch(machine, 1);
    gs_operand r;
    r.width = width;
    r.reg = extended || width == 1 ? explicit_reg32(cpu, selector) : reg32(cpu, opcode & 7u);
    r.shift = width == 1 ? (selector & 3u) * 8 : width == 2 ? (selector & 2u) * 8 : 0;
    if (!r.reg)
        return 0;
    gs_operand current = current_register(cpu, sub, width);
    unsigned group = sub & 0xf8u;

    if (group >= 0x40 && group <= 0x58) {               /* MUL/MULS/DIV/DIVS R,r */
        if (width == 4)
            return 0;
        return multiply_divide(cpu, (group - 0x40) >> 3, double_register(cpu, sub, width),
                               get(r), width) + x;
    }
    if (group == 0x60 || group == 0x68) {               /* INC/DEC #3,r */
        uint32_t step = sub & 7u ? sub & 7u : 8u;
        uint32_t old = get(r);
        uint32_t value = group == 0x60 ? old + step : old - step;
        if (width == 1) {                               /* Only bytes set flags. */
            unsigned carry = cpu->sr & CARRY;
            if (group == 0x60)
                add(cpu, old, step, 0, 1);
            else
                subtract(cpu, old, step, 1);
            set_flags(cpu, CARRY, carry);
        }
        put(r, value);
        return 2 + (width != 2 ? x : 0);
    }
    if (group == 0x70 || group == 0x78) {               /* SCC cc,r */
        if (width == 4)
            return 0;
        put(r, condition(cpu->sr, sub));
        return 2 + (width == 1 ? x : 0);
    }
    if (group == 0x88) {                                /* LD R,r */
        put(current, get(r));
        return 2 + x;
    }
    if (group == 0x98) {                                /* LD r,R */
        put(r, get(current));
        return 2 + x;
    }
    if (group == 0xa8) {                                /* LD r,#3 */
        put(r, sub & 7u);
        return width == 4 ? 4 + x : 2;
    }
    if (group == 0xb8) {                                /* EX R,r */
        if (width == 4)
            return 0;
        uint32_t old = get(current);
        put(current, get(r));
        put(r, old);
        return 3 + x;
    }
    if (group >= 0x80 && (sub & 8u) == 0) {             /* ALU R,r */
        unsigned operation = (sub >> 4) - 8u;
        uint32_t value = alu(cpu, operation, get(current), get(r), width);
        if (operation != 7)
            put(current, value);
        if (width == 1 && (operation == 0 || operation == 2))
            return 2;
        return 2 + x;
    }
    if (sub >= 0xc8 && sub <= 0xcf) {                   /* ALU r,# */
        unsigned operation = sub - 0xc8u;
        uint32_t value = alu(cpu, operation, get(r), fetch(machine, width), width);
        if (operation != 7)
            put(r, value);
        if (width == 4)
            return 6 + x;
        if (operation == 7)
            return (width == 1 ? 3 : 4) + x;
        return width == 1 ? 3 : 4;
    }
    if (group == 0xd8) {                                /* CP r,#3 */
        if (width == 4)
            return 0;
        subtract(cpu, get(r), sub & 7u, width);
        return 2 + (width == 2 ? x : 0);
    }
    if (group == 0xe8 || group == 0xf8) {               /* RLC..SRL #4,r or A,r */
        unsigned count = (group == 0xf8 ? *reg32(cpu, 0) : fetch(machine, 1)) & 15u;
        if (!count)
            count = 16;
        unsigned kind = sub & 7u;
        put(r, rotate_shift(cpu, kind, get(r), width, count));
        unsigned cost = 3 + count / 4;
        if (width == 4)
            return cost + x;
        return cost + (width == 2 && kind < 2 ? x : 0);
    }
    if (sub >= 0x20 && sub <= 0x2c && (sub & 7u) <= 4) { /* carry and bit, #4 or A */
        if (width == 4)
            return 0;
        unsigned bit = (sub & 8u ? *reg32(cpu, 0) : fetch(machine, 1)) & 15u;
        uint32_t value = carry_bit(cpu, sub & 7u, get(r), bit);
        if ((sub & 7u) == 4)
            put(r, value);
        return 3 + x;
    }
    if (sub >= 0x30 && sub <= 0x34) {                   /* RES SET CHG BIT TSET #4,r */
        if (width == 4)
            return 0;
        uint32_t bit = fetch(machine, 1) & (8 * width - 1);
        uint32_t value = get(r);
        if (sub == 0x33 || sub == 0x34)
            test_bit(cpu, value, bit);
        if (sub == 0x30)
            put(r, value & ~(UINT32_C(1) << bit));
        else if (sub == 0x31 || sub == 0x34)
            put(r, value | (UINT32_C(1) << bit));
        else if (sub == 0x32)
            put(r, value ^ (UINT32_C(1) << bit));
        return (sub == 0x34 ? 4 : 3) + x;
    }
    if (sub >= 0x38 && sub <= 0x3e && sub != 0x3b) {    /* MINC/MDEC #,r */
        if (width != 2)
            return 0;
        unsigned step = 1u << (sub & 3u);
        unsigned limit = fetch(machine, 2);
        unsigned modulus = (uint16_t)(limit + step);
        if (!modulus)
            return 0;
        unsigned value = get(r);
        if (sub < 0x3c)
            value += value % modulus == limit ? 0u - limit : step;
        else
            value += value % modulus == 0 ? limit : 0u - step;
        put(r, value);
        return 5 + x;
    }
    switch (sub) {
    case 0x03:                                          /* LD r,# */
        put(r, fetch(machine, width));
        return width == 1 ? 3 : width == 2 ? 4 : 6 + x;
    case 0x04:                                          /* PUSH r */
        cpu->sp -= width;                               /* PUSH XSP stores the new value. */
        write_le(machine, cpu->sp, get(r), width);
        return (width == 4 ? 6 : 4) + x;
    case 0x05:                                          /* POP r */
        put(r, read_le(machine, cpu->sp, width));
        cpu->sp += width;
        return (width == 4 ? 7 : 5) + x;
    case 0x06:                                          /* CPL r */
        if (width == 4)
            return 0;
        put(r, ~get(r));
        set_flags(cpu, 0, HALF_CARRY | SUBTRACT);
        return 2;
    case 0x07:                                          /* NEG r */
        if (width == 4)
            return 0;
        put(r, subtract(cpu, 0, get(r), width));
        return 2;
    case 0x08: case 0x09: case 0x0a: case 0x0b: {       /* MUL/MULS/DIV/DIVS rr,# */
        if (width == 4)
            return 0;
        /* rr is the double-width register holding r. */
        gs_operand dest = {r.reg, r.shift & 16u, 2 * width};
        if (width == 2)
            dest.shift = 0;
        unsigned cost = multiply_divide(cpu, sub - 8u, dest, fetch(machine, width), width);
        if (width == 1 && sub == 0x08)
            cost = 12;
        return cost + x;
    }
    case 0x0c: {                                        /* LINK r,d16 */
        if (width != 4)
            return 0;
        uint32_t displacement = fetch(machine, 2);
        push(machine, *r.reg, 4);
        *r.reg = cpu->sp;
        cpu->sp += (uint32_t)as_signed(displacement, 2);
        return 8 + x;
    }
    case 0x0d:                                          /* UNLK r */
        if (width != 4)
            return 0;
        cpu->sp = *r.reg;
        *r.reg = pop(machine, 4);
        return 7 + x;
    case 0x0e: case 0x0f: {                             /* BS1F/BS1B A,r */
        if (width != 2)
            return 0;
        unsigned value = get(r), found = 16;
        for (unsigned i = 0; i < 16; ++i) {
            unsigned bit = sub == 0x0e ? i : 15 - i;
            if (value & (1u << bit)) {
                found = bit;
                break;
            }
        }
        set_flags(cpu, OVERFLOW, found == 16 ? OVERFLOW : 0);
        if (found < 16)
            set_a(cpu, (uint8_t)found);
        return 3 + x;
    }
    case 0x10: {                                        /* DAA r */
        if (width != 1)
            return 0;
        uint8_t old = (uint8_t)get(r);
        bool negative = (cpu->sr & SUBTRACT) != 0;
        bool carry = (cpu->sr & CARRY) || (!negative && old > 0x99);
        bool adjust_low = (cpu->sr & HALF_CARRY) || (!negative && (old & 15) > 9);
        unsigned adjustment = (carry ? 0x60u : 0) + (adjust_low ? 6u : 0);
        uint8_t value = (uint8_t)(negative ? old - adjustment : old + adjustment);
        set_flags(cpu, SIGN | ZERO | HALF_CARRY | PARITY | CARRY,
                  sign_zero(value, 1) | ((old ^ value) & HALF_CARRY) |
                  even_parity(value) | (carry ? CARRY : 0));
        put(r, value);
        return 4 + x;
    }
    case 0x12:                                          /* EXTZ r */
        if (width == 1)
            return 0;
        put(r, get(r) & width_mask(width / 2));
        return 3 + (width == 4 ? x : 0);
    case 0x13:                                          /* EXTS r */
        if (width == 1)
            return 0;
        put(r, (uint32_t)as_signed(get(r) & width_mask(width / 2), width / 2));
        return 3 + (width == 4 ? x : 0);
    case 0x14:                                          /* PAA r */
        if (width == 1)
            return 0;
        put(r, get(r) + (get(r) & 1u));
        return 4 + x;
    case 0x16: {                                        /* MIRR r */
        if (width != 2)
            return 0;
        uint32_t value = get(r), mirrored = 0;
        for (unsigned i = 0; i < 16; ++i)
            mirrored |= ((value >> i) & 1u) << (15 - i);
        put(r, mirrored);
        return 3 + x;
    }
    case 0x19: {                                        /* MULA rr */
        if (width != 2)
            return 0;
        uint32_t *dest = reg32(cpu, opcode & 7u), *xhl = reg32(cpu, 3);
        if (extended)
            dest = r.reg;
        int64_t product = as_signed(read_le(machine, *reg32(cpu, 2), 2), 2) *
                          as_signed(read_le(machine, *xhl, 2), 2);
        int64_t sum = as_signed(*dest, 4) + product;
        *dest = (uint32_t)sum;
        *xhl -= 2;
        set_flags(cpu, SIGN | ZERO | OVERFLOW, sign_zero(*dest, 4) |
                  (sum != as_signed(*dest, 4) ? OVERFLOW : 0));
        return 19 + x;
    }
    case 0x1c: {                                        /* DJNZ r,d8 */
        if (width == 4)
            return 0;
        uint32_t remaining = (get(r) - 1) & width_mask(width);
        put(r, remaining);
        return decrement_branch(machine, remaining) + x;
    }
    case 0x2e: case 0x2f: {                             /* LDC cr,r and r,cr */
        uint32_t *control = dma_register(cpu, fetch(machine, 1), width);
        if (!control)
            return 0;
        if (sub == 0x2e)
            *control = get(r);
        else
            put(r, *control);
        return 3 + x;
    }
    default:
        return 0;
    }
}

/* First byte 80-EF with a memory source operand. */
static unsigned load_from_memory(gs_machine *machine, unsigned opcode, unsigned width)
{
    uint32_t address;
    unsigned mode = memory_address(machine, opcode, &address);
    if (!mode)
        return 0;
    unsigned sub = fetch(machine, 1);
    gs_main_cpu *cpu = &machine->run.main;
    unsigned group = sub & 0xf8u;
    unsigned extra = mode - 1u;
    gs_operand current = current_register(cpu, sub, width);

    if (group == 0x20) {                                /* LD R,(mem) */
        put(current, read_le(machine, address, width));
        return (width == 4 ? 6 : 4) + extra;
    }
    if (sub >= 0x80) {                                  /* ALU R,(mem) and (mem),R */
        unsigned operation = (sub >> 4) - 8u;
        bool to_memory = (sub & 8u) != 0;
        uint32_t memory = read_le(machine, address, width);
        uint32_t lhs = to_memory ? memory : get(current);
        uint32_t value = alu(cpu, operation, lhs, to_memory ? get(current) : memory, width);
        unsigned cost = width == 4 ? 6 : 4;
        if (operation != 7) {
            if (to_memory) {
                write_le(machine, address, value, width);
                cost += width + (width == 1);
            } else {
                put(current, value);
            }
        }
        return cost + extra;
    }
    if (width == 4)
        return 0;
    if (group == 0x30) {                                /* EX (mem),R */
        uint32_t old = read_le(machine, address, width);
        write_le(machine, address, get(current), width);
        put(current, old);
        return 6 + extra;
    }
    if (group == 0x38) {                                /* ALU (mem),# */
        unsigned operation = sub & 7u;
        uint32_t immediate = fetch(machine, width);
        uint32_t value = alu(cpu, operation, read_le(machine, address, width),
                             immediate, width);
        if (operation == 7)
            return 4 + width + extra;
        write_le(machine, address, value, width);
        return 6 + width + extra;
    }
    if (group >= 0x40 && group <= 0x58) {               /* MUL/MULS/DIV/DIVS R,(mem) */
        unsigned operation = (group - 0x40) >> 3;
        unsigned cost = multiply_divide(cpu, operation, double_register(cpu, sub, width),
                                        read_le(machine, address, width), width);
        if (operation < 2)
            cost = width == 1 ? 13 : operation ? 14 : 16;
        return cost + extra;
    }
    if (group == 0x60 || group == 0x68) {               /* INC/DEC #3,(mem) */
        uint32_t step = sub & 7u ? sub & 7u : 8u;
        uint16_t carry = cpu->sr & CARRY;
        uint32_t old = read_le(machine, address, width);
        uint32_t value = group == 0x68 ? subtract(cpu, old, step, width) :
                                         add(cpu, old, step, 0, width);
        set_flags(cpu, CARRY, carry);
        write_le(machine, address, value, width);
        return 6 + extra;
    }
    if (group == 0x78) {                                /* RLC..SRL (mem) */
        uint32_t old = read_le(machine, address, width);
        write_le(machine, address, rotate_shift(cpu, sub & 7u, old, width, 1), width);
        return 6 + extra;
    }
    bool indirect = opcode < 0xa0 && !(opcode & 8u);
    if (indirect && (sub & 0xfc) == 0x10 && ((opcode & 7u) == 3 || (opcode & 7u) == 5))
        return transfer_block(machine, opcode & 7u, width, sub);
    if (indirect && (sub & 0xfc) == 0x14)
        return compare_block(machine, opcode & 7u, width, sub);
    switch (sub) {
    case 0x04:                                          /* PUSH (mem) */
        push(machine, read_le(machine, address, width), width);
        return 6 + extra;
    case 0x06: case 0x07: {                             /* RLD/RRD A,(mem) */
        if (width != 1)
            return 0;
        uint32_t *xwa = reg32(cpu, 0);
        unsigned a = *xwa & 0xff, memory = gs_bus_read(machine, address);
        unsigned value, low;
        if (sub == 0x06) {
            value = ((memory << 4) | (a & 15u)) & 0xff;
            low = memory >> 4;
        } else {
            value = ((memory >> 4) | (a << 4)) & 0xff;
            low = memory & 15u;
        }
        a = (a & 0xf0u) | low;
        gs_bus_write(machine, address, (uint8_t)value);
        set_a(cpu, (uint8_t)a);
        set_flags(cpu, SIGN | ZERO | HALF_CARRY | PARITY | SUBTRACT,
                  sign_zero(a, 1) | even_parity(a));
        return 12 + extra;
    }
    case 0x19:                                          /* LD (nn),(mem) */
        write_le(machine, fetch(machine, 2), read_le(machine, address, width), width);
        return 8 + extra;
    default:
        return 0;
    }
}

/* First byte B0-BF or F0-F5: a memory destination operand. */
static unsigned store_to_memory(gs_machine *machine, unsigned opcode)
{
    gs_main_cpu *cpu = &machine->run.main;
    uint32_t address;
    unsigned mode = memory_address(machine, opcode, &address);
    if (!mode)
        return 0;
    unsigned sub = fetch(machine, 1);
    unsigned extra = mode - 1u;
    unsigned group = sub & 0xf8u;
    unsigned bit = sub & 7u;

    if (sub == 0x00 || sub == 0x02) {                   /* LD (mem),# */
        unsigned width = 1 + sub / 2;
        write_le(machine, address, fetch(machine, width), width);
        return 5 + extra + (width == 2);
    }
    if (sub == 0x04 || sub == 0x06) {                   /* POP (mem) */
        unsigned width = 1 + (sub == 0x06);
        write_le(machine, address, pop(machine, width), width);
        return 7 + extra;
    }
    if (sub == 0x14 || sub == 0x16) {                   /* LD (mem),(nn) */
        unsigned width = 1 + (sub & 2u) / 2;
        uint32_t source = fetch(machine, 2);
        write_le(machine, address, read_le(machine, source, width), width);
        return 8 + extra;
    }
    if (sub >= 0x28 && sub <= 0x2c) {                   /* carry ops A,(mem) */
        unsigned value = gs_bus_read(machine, address);
        unsigned number = *reg32(cpu, 0) & 7u;
        uint32_t result = carry_bit(cpu, sub & 7u, value, number);
        if (sub == 0x2c)
            gs_bus_write(machine, address, (uint8_t)result);
        return 8 + extra;
    }
    switch (group) {
    case 0x20:                                          /* LDA R16,mem */
        set_word(reg32(cpu, bit), (uint16_t)address);
        return 4 + extra;
    case 0x30:                                          /* LDA R32,mem */
        *reg32(cpu, bit) = address;
        return 4 + extra;
    case 0x40: case 0x50: case 0x60: {                  /* LD (mem),R */
        unsigned width = 1u << ((group - 0x40) >> 4);
        write_le(machine, address, get(current_register(cpu, sub, width)), width);
        return (width == 4 ? 6 : 4) + extra;
    }
    case 0x80: case 0x88: case 0x90: case 0x98: case 0xa0: { /* carry ops #3,(mem) */
        unsigned operation = (group - 0x80) >> 3;
        uint32_t result = carry_bit(cpu, operation, gs_bus_read(machine, address), bit);
        if (operation == 4)
            gs_bus_write(machine, address, (uint8_t)result);
        return 8 + extra;
    }
    case 0xa8: case 0xb0: case 0xb8: case 0xc0: {       /* TSET RES SET CHG #3,(mem) */
        unsigned value = gs_bus_read(machine, address);
        unsigned mask = 1u << bit;
        if (group == 0xa8)
            test_bit(cpu, value, bit);
        value = group == 0xb0 ? value & ~mask : group == 0xc0 ? value ^ mask : value | mask;
        gs_bus_write(machine, address, (uint8_t)value);
        return (group == 0xa8 ? 10 : 7) + extra;
    }
    case 0xc8:                                          /* BIT #3,(mem) */
        test_bit(cpu, gs_bus_read(machine, address), bit);
        return 6 + extra;
    default:
        break;
    }
    if ((sub & 0xf0) == 0xd0 || (sub & 0xf0) == 0xe0)   /* JP/CALL cc,mem */
        return jump_or_call(machine, sub, address) + extra;
    if ((sub & 0xf0) == 0xf0) {                         /* RET cc */
        if (!condition(cpu->sr, sub))
            return 4 + extra;
        cpu->pc = pop(machine, 4) & 0xffffff;
        return 12 + extra;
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
    if (opcode >= 0xc7 && opcode <= 0xef && ((opcode & 0x0f) >= 7))
        return execute_register(machine, opcode);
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
    case 0x09: push(machine, fetch(machine, 1), 1); return 4; /* PUSH n */
    case 0x0c: case 0x0d: {                                /* INCF, DECF */
        unsigned bank = (cpu->sr >> RFP_SHIFT) + (opcode == 0x0c ? 1u : 7u);
        cpu->sr = (uint16_t)((cpu->sr & 0xf8ff) | ((bank & 7u) << RFP_SHIFT));
        return 2;
    }
    case 0x12:                                             /* CCF */
        set_flags(cpu, SUBTRACT | CARRY, (cpu->sr & CARRY) ^ CARRY);
        return 2;
    case 0x16: {                                           /* EX F,F' */
        uint8_t flags = (uint8_t)cpu->sr;
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | cpu->alternate_flags);
        cpu->alternate_flags = flags;
        return 2;
    }
    case 0x18: push(machine, cpu->sr, 1); return 3;        /* PUSH F */
    case 0x19:                                             /* POP F */
        cpu->sr = (uint16_t)((cpu->sr & 0xff00) | pop(machine, 1));
        return 4;
    case 0x1a: cpu->pc = fetch(machine, 2); return 5;       /* JP nn (16-bit) */
    case 0x1c:                                             /* CALL nn (16-bit) */
        address = fetch(machine, 2);
        push(machine, cpu->pc, 4);
        cpu->pc = address;
        return 9;
    case 0xf7: {                                           /* LDX (n),n */
        fetch(machine, 1);
        address = fetch(machine, 1);
        fetch(machine, 1);
        uint8_t value = (uint8_t)fetch(machine, 1);
        fetch(machine, 1);
        gs_bus_write(machine, address, value);
        return 9;
    }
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
    /* 73h holds timers 0 and 1, 74h timers 2 and 3. */
    unsigned timer_flag = 0, pending_timer = 0;
    for (unsigned timer = 0; timer < 4; ++timer) {
        unsigned shift = 4 * (timer & 1u);
        unsigned control = machine->run.io[0x73 + timer / 2] >> shift;
        unsigned level = control & 7u;
        if ((control & 8u) && level != 7 && level > priority) {
            priority = level;
            pending_timer = timer;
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
            machine->run.io[0x73 + pending_timer / 2] &= (uint8_t)~timer_flag;
            vector = 0xffff40 + 4 * pending_timer;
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
