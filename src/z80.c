/* The sound CPU: a Z80, decoded by the usual x/y/z opcode fields so that every
   opcode has a meaning. Bus, tone generator and interrupt lines are elsewhere. */
#include "pocket.h"

enum { CF = 1, NF = 2, PV = 4, XF = 8, HF = 0x10, YF = 0x20, ZF = 0x40, SF = 0x80 };
enum { B, C, D, E, H, L, A = 7 };

typedef struct {
    gs_machine *machine;
    gs_sound_cpu *cpu;
    uint16_t *index; /* IX or IY while prefixed, otherwise NULL for HL. */
} z80;

static uint8_t read8(z80 *z, uint16_t address)
{
    return gs_sound_read(z->machine, address);
}

static void write8(z80 *z, uint16_t address, uint8_t value)
{
    gs_sound_write(z->machine, address, value);
}

static uint16_t read16(z80 *z, uint16_t address)
{
    unsigned low = read8(z, address);
    return (uint16_t)(low | (unsigned)read8(z, (uint16_t)(address + 1)) << 8);
}

static void write16(z80 *z, uint16_t address, uint16_t value)
{
    write8(z, address, (uint8_t)value);
    write8(z, (uint16_t)(address + 1), (uint8_t)(value >> 8));
}

static uint8_t fetch(z80 *z)
{
    return read8(z, z->cpu->pc++);
}

static uint16_t fetch16(z80 *z)
{
    unsigned low = fetch(z);
    return (uint16_t)(low | (unsigned)fetch(z) << 8);
}

static uint8_t fetch_opcode(z80 *z)
{
    z->cpu->r = (uint8_t)((z->cpu->r & 0x80) | ((z->cpu->r + 1) & 0x7f));
    return fetch(z);
}

static void push(z80 *z, uint16_t value)
{
    write8(z, --z->cpu->sp, (uint8_t)(value >> 8));
    write8(z, --z->cpu->sp, (uint8_t)value);
}

static uint16_t pop(z80 *z)
{
    unsigned low = read8(z, z->cpu->sp++);
    return (uint16_t)(low | (unsigned)read8(z, z->cpu->sp++) << 8);
}

static uint16_t pair_at(const gs_sound_cpu *cpu, unsigned high)
{
    return (uint16_t)((unsigned)cpu->gpr[high] << 8 | cpu->gpr[high + 1]);
}

static void set_pair_at(gs_sound_cpu *cpu, unsigned high, uint16_t value)
{
    cpu->gpr[high] = (uint8_t)(value >> 8);
    cpu->gpr[high + 1] = (uint8_t)value;
}

static uint16_t hl(z80 *z)
{
    return z->index ? *z->index : pair_at(z->cpu, H);
}

static void set_hl(z80 *z, uint16_t value)
{
    if (z->index)
        *z->index = value;
    else
        set_pair_at(z->cpu, H, value);
}

/* BC, DE, HL (or the index register), SP. */
static uint16_t pair(z80 *z, unsigned p)
{
    return p == 3 ? z->cpu->sp : p == 2 ? hl(z) : pair_at(z->cpu, 2 * p);
}

static void set_pair(z80 *z, unsigned p, uint16_t value)
{
    if (p == 3)
        z->cpu->sp = value;
    else if (p == 2)
        set_hl(z, value);
    else
        set_pair_at(z->cpu, 2 * p, value);
}

/* A register operand other than (HL). A prefix turns H and L into halves. */
static uint8_t reg(z80 *z, unsigned code)
{
    if (z->index && (code == H || code == L))
        return (uint8_t)(code == H ? *z->index >> 8 : *z->index);
    return z->cpu->gpr[code];
}

static void set_reg(z80 *z, unsigned code, uint8_t value)
{
    if (z->index && code == H)
        *z->index = (uint16_t)((*z->index & 0x00ff) | (unsigned)value << 8);
    else if (z->index && code == L)
        *z->index = (uint16_t)((*z->index & 0xff00) | value);
    else
        z->cpu->gpr[code] = value;
}

/* (HL), or (IX+d) with its displacement and extra time. */
static uint16_t memory_operand(z80 *z, unsigned *cost, unsigned extra)
{
    if (!z->index)
        return pair_at(z->cpu, H);
    int displacement = fetch(z);
    if (displacement >= 0x80)
        displacement -= 0x100;
    *cost += extra;
    return (uint16_t)(*z->index + displacement);
}

static unsigned parity(uint8_t value)
{
    value ^= value >> 4;
    value ^= value >> 2;
    value ^= value >> 1;
    return value & 1 ? 0 : PV;
}

static unsigned szxy(uint8_t value)
{
    return (value & (SF | YF | XF)) | (!value ? ZF : 0);
}

static bool condition(const gs_sound_cpu *cpu, unsigned code)
{
    static const uint8_t flags[] = {ZF, CF, PV, SF};
    return ((cpu->flags & flags[code >> 1]) != 0) == ((code & 1) != 0);
}

static uint8_t add8(gs_sound_cpu *cpu, unsigned lhs, unsigned rhs, unsigned carry)
{
    unsigned sum = lhs + rhs + carry;
    uint8_t value = (uint8_t)sum;
    cpu->flags = (uint8_t)(szxy(value) | ((lhs ^ rhs ^ value) & HF) |
        ((~(lhs ^ rhs) & (lhs ^ value) & 0x80) ? PV : 0) | (sum >> 8));
    return value;
}

static uint8_t sub8(gs_sound_cpu *cpu, unsigned lhs, unsigned rhs, unsigned borrow)
{
    uint8_t value = (uint8_t)(lhs - rhs - borrow);
    cpu->flags = (uint8_t)(szxy(value) | NF | ((lhs ^ rhs ^ value) & HF) |
        (((lhs ^ rhs) & (lhs ^ value) & 0x80) ? PV : 0) | (lhs < rhs + borrow ? CF : 0));
    return value;
}

/* ADD ADC SUB SBC AND XOR OR CP, on the accumulator. */
static void alu(gs_sound_cpu *cpu, unsigned operation, uint8_t rhs)
{
    uint8_t *a = &cpu->gpr[A];
    unsigned carry = cpu->flags & CF;
    switch (operation) {
    case 0: *a = add8(cpu, *a, rhs, 0); return;
    case 1: *a = add8(cpu, *a, rhs, carry); return;
    case 2: *a = sub8(cpu, *a, rhs, 0); return;
    case 3: *a = sub8(cpu, *a, rhs, carry); return;
    case 7: /* CP takes bits 3 and 5 from its operand. */
        (void)sub8(cpu, *a, rhs, 0);
        cpu->flags = (uint8_t)((cpu->flags & ~(YF | XF)) | (rhs & (YF | XF)));
        return;
    default:
        *a = (uint8_t)(operation == 4 ? *a & rhs : operation == 5 ? *a ^ rhs : *a | rhs);
        cpu->flags = (uint8_t)(szxy(*a) | parity(*a) | (operation == 4 ? HF : 0));
    }
}

static uint8_t increment(gs_sound_cpu *cpu, uint8_t old, bool down)
{
    uint8_t value = (uint8_t)(old + (down ? -1 : 1));
    cpu->flags = (uint8_t)((cpu->flags & CF) | szxy(value) | ((old ^ value) & HF) |
        (old == (down ? 0x80 : 0x7f) ? PV : 0) | (down ? NF : 0));
    return value;
}

static uint16_t add16(gs_sound_cpu *cpu, uint16_t lhs, uint16_t rhs)
{
    uint32_t sum = (uint32_t)lhs + rhs;
    cpu->flags = (uint8_t)((cpu->flags & (SF | ZF | PV)) | ((sum >> 8) & (YF | XF)) |
        (((lhs ^ rhs ^ sum) >> 8) & HF) | (sum >> 16));
    return (uint16_t)sum;
}

static uint16_t adc16(gs_sound_cpu *cpu, uint16_t lhs, uint16_t rhs, bool down)
{
    unsigned carry = cpu->flags & CF;
    uint32_t sum = down ? (uint32_t)lhs - rhs - carry : (uint32_t)lhs + rhs + carry;
    uint16_t value = (uint16_t)sum;
    uint32_t relation = down ? lhs ^ rhs : ~(uint32_t)(lhs ^ rhs);
    cpu->flags = (uint8_t)(((value >> 8) & (SF | YF | XF)) | (!value ? ZF : 0) |
        (((lhs ^ rhs ^ value) >> 8) & HF) | ((relation & (lhs ^ value) & 0x8000) ? PV : 0) |
        (sum > 0xffff ? CF : 0) | (down ? NF : 0));
    return value;
}

/* RLC RRC RL RR SLA SRA SLL SRL. SLL is undocumented and shifts in a one. */
static uint8_t rotate(gs_sound_cpu *cpu, unsigned operation, uint8_t value)
{
    bool right = (operation & 1) != 0;
    unsigned carry = right ? value & 1u : value >> 7;
    unsigned incoming = operation < 2 ? carry : operation < 4 ? cpu->flags & CF :
                        operation == 5 ? value >> 7 : operation == 6;
    value = (uint8_t)(right ? (value >> 1) | (incoming << 7) : (value << 1) | incoming);
    cpu->flags = (uint8_t)(szxy(value) | parity(value) | carry);
    return value;
}

static void test_bit(gs_sound_cpu *cpu, uint8_t value, unsigned bit, unsigned xy)
{
    bool set = (value & (1u << bit)) != 0;
    cpu->flags = (uint8_t)((cpu->flags & CF) | HF | (xy & (YF | XF)) |
        (!set ? ZF | PV : bit == 7 ? SF : 0));
}

/* RLCA RRCA RLA RRA DAA CPL SCF CCF. */
static void accumulator(gs_sound_cpu *cpu, unsigned operation)
{
    uint8_t *a = &cpu->gpr[A];
    unsigned keep = cpu->flags & (SF | ZF | PV), carry = cpu->flags & CF;
    if (operation < 4) {
        unsigned out = operation & 1 ? *a & 1u : *a >> 7;
        unsigned in = operation < 2 ? out : carry;
        *a = (uint8_t)(operation & 1 ? (*a >> 1) | (in << 7) : (*a << 1) | in);
        cpu->flags = (uint8_t)(keep | (*a & (YF | XF)) | out);
    } else if (operation == 4) {
        unsigned flags = cpu->flags, adjust = 0;
        if ((flags & HF) || (*a & 15) > 9)
            adjust = 6;
        if (carry || *a > 0x99) {
            adjust |= 0x60;
            carry = CF;
        }
        uint8_t value = (uint8_t)(flags & NF ? *a - adjust : *a + adjust);
        cpu->flags = (uint8_t)(szxy(value) | parity(value) | ((*a ^ value) & HF) |
                               (flags & NF) | carry);
        *a = value;
    } else if (operation == 5) {
        *a ^= 0xff;
        cpu->flags = (uint8_t)((cpu->flags & (SF | ZF | PV | CF)) | (*a & (YF | XF)) | HF | NF);
    } else if (operation == 6) {
        cpu->flags = (uint8_t)(keep | (*a & (YF | XF)) | CF);
    } else {
        cpu->flags = (uint8_t)(keep | (*a & (YF | XF)) | (carry ? HF : CF));
    }
}

static unsigned execute_cb(z80 *z)
{
    gs_sound_cpu *cpu = z->cpu;
    unsigned cost = 0, extra = 0;
    uint16_t address = 0;
    if (z->index) /* DDCB d op: the displacement precedes the opcode. */
        address = memory_operand(z, &extra, 8);
    unsigned opcode = z->index ? fetch(z) : fetch_opcode(z);
    unsigned x = opcode >> 6, y = (opcode >> 3) & 7, r = opcode & 7;
    bool memory = z->index || r == 6;
    if (memory && !z->index)
        address = pair_at(cpu, H);
    uint8_t value = memory ? read8(z, address) : cpu->gpr[r];
    if (x == 1) {
        test_bit(cpu, value, y, memory ? address >> 8 : value);
        return memory ? 12 + extra : 8;
    }
    if (x == 0)
        value = rotate(cpu, y, value);
    else
        value = (uint8_t)(x == 2 ? value & ~(1u << y) : value | (1u << y));
    if (memory)
        write8(z, address, value);
    if (r != 6) /* Indexed forms also copy the result into a register. */
        cpu->gpr[r] = value;
    cost = memory ? 15 + extra : 8;
    return cost;
}

/* LDI, CPI, INI, OUTI and their decrementing and repeating forms. */
static unsigned block(z80 *z, unsigned y, unsigned kind, uint16_t start)
{
    gs_sound_cpu *cpu = z->cpu;
    int step = y & 1 ? -1 : 1;
    uint16_t source = pair_at(cpu, H), count = pair_at(cpu, B);
    bool again;
    if (kind == 0) { /* LDI */
        uint8_t value = read8(z, source);
        write8(z, pair_at(cpu, D), value);
        set_pair_at(cpu, D, (uint16_t)(pair_at(cpu, D) + step));
        set_pair_at(cpu, B, --count);
        unsigned sum = cpu->gpr[A] + value;
        cpu->flags = (uint8_t)((cpu->flags & (SF | ZF | CF)) | (sum & XF) |
            ((sum & 2) << 4) | (count ? PV : 0));
        again = count != 0;
    } else if (kind == 1) { /* CPI */
        uint8_t value = read8(z, source);
        uint8_t result = (uint8_t)(cpu->gpr[A] - value);
        unsigned half = (cpu->gpr[A] ^ value ^ result) & HF;
        unsigned adjusted = result - (half ? 1u : 0u);
        set_pair_at(cpu, B, --count);
        cpu->flags = (uint8_t)((cpu->flags & CF) | NF | (result & SF) | (!result ? ZF : 0) |
            half | (adjusted & XF) | ((adjusted & 2) << 4) | (count ? PV : 0));
        again = count != 0 && result != 0;
    } else { /* Port transfers. No port supplies data on this board. */
        uint8_t value = 0xff;
        unsigned other;
        if (kind == 2) {
            write8(z, source, value);
            other = (uint8_t)(cpu->gpr[C] + step);
            --cpu->gpr[B];
        } else {
            value = read8(z, source);
            --cpu->gpr[B];
            gs_sound_port_write(z->machine);
            other = (uint8_t)(source + step);
        }
        unsigned sum = value + other;
        cpu->flags = (uint8_t)(szxy(cpu->gpr[B]) | ((value & 0x80) ? NF : 0) |
            (sum > 255 ? HF | CF : 0) | parity((uint8_t)((sum & 7) ^ cpu->gpr[B])));
        again = cpu->gpr[B] != 0;
    }
    set_pair_at(cpu, H, (uint16_t)(source + step));
    if (y >= 6 && again) {
        cpu->pc = start;
        return 21;
    }
    return 16;
}

static unsigned execute_ed(z80 *z, uint16_t start)
{
    gs_sound_cpu *cpu = z->cpu;
    z->index = NULL;
    unsigned opcode = fetch_opcode(z);
    unsigned x = opcode >> 6, y = (opcode >> 3) & 7, r = opcode & 7;
    if (x == 2 && y >= 4 && r <= 3)
        return block(z, y, r, start);
    if (x != 1)
        return 8;
    switch (r) {
    case 0: /* IN r,(C) */
        if (y != 6)
            cpu->gpr[y] = 0xff;
        cpu->flags = (uint8_t)((cpu->flags & CF) | szxy(0xff) | parity(0xff));
        return 12;
    case 1: /* OUT (C),r */
        gs_sound_port_write(z->machine);
        return 12;
    case 2:
        set_pair_at(cpu, H, adc16(cpu, pair_at(cpu, H), pair(z, y >> 1), !(y & 1)));
        return 15;
    case 3: {
        uint16_t address = fetch16(z);
        if (y & 1)
            set_pair(z, y >> 1, read16(z, address));
        else
            write16(z, address, pair(z, y >> 1));
        return 20;
    }
    case 4: {
        uint8_t old = cpu->gpr[A];
        cpu->gpr[A] = sub8(cpu, 0, old, 0);
        return 8;
    }
    case 5: /* RETN and RETI */
        cpu->iff1 = cpu->iff2;
        cpu->pc = pop(z);
        return 14;
    case 6:
        cpu->interrupt_mode = (uint8_t)((y & 3) < 2 ? 0 : (y & 3) - 1);
        return 8;
    default:
        break;
    }
    uint8_t *a = &cpu->gpr[A];
    if (y == 0) {
        cpu->i = *a;
        return 9;
    }
    if (y == 1) {
        cpu->r = *a;
        return 9;
    }
    if (y < 4) {
        *a = y == 2 ? cpu->i : cpu->r;
        cpu->flags = (uint8_t)((cpu->flags & CF) | szxy(*a) | (cpu->iff2 ? PV : 0));
        return 9;
    }
    if (y < 6) { /* RRD and RLD rotate digits between A and (HL). */
        uint16_t address = pair_at(cpu, H);
        unsigned memory = read8(z, address), low = *a & 15u;
        if (y == 4) {
            *a = (uint8_t)((*a & 0xf0) | (memory & 15));
            write8(z, address, (uint8_t)((memory >> 4) | (low << 4)));
        } else {
            *a = (uint8_t)((*a & 0xf0) | (memory >> 4));
            write8(z, address, (uint8_t)((memory << 4) | low));
        }
        cpu->flags = (uint8_t)((cpu->flags & CF) | szxy(*a) | parity(*a));
        return 18;
    }
    return 8;
}

static unsigned execute(z80 *z)
{
    gs_sound_cpu *cpu = z->cpu;
    uint16_t start = cpu->pc;
    unsigned cost = 0;
    unsigned opcode = fetch_opcode(z);
    while (opcode == 0xdd || opcode == 0xfd) {
        z->index = opcode == 0xdd ? &cpu->ix : &cpu->iy;
        cost += 4;
        /* A run of prefixes must not stall the scheduler. */
        if (cost > 16)
            return cost;
        opcode = fetch_opcode(z);
    }
    unsigned x = opcode >> 6, y = (opcode >> 3) & 7, r = opcode & 7;
    unsigned p = y >> 1, q = y & 1;
    uint8_t *a = &cpu->gpr[A];
    uint16_t address;

    if (x == 1) {
        if (opcode == 0x76) {
            cpu->halted = true;
            return cost + 4;
        }
        if (r == 6) { /* LD r,(HL) keeps the real H and L. */
            address = memory_operand(z, &cost, 8);
            cpu->gpr[y] = read8(z, address);
            return cost + 7;
        }
        if (y == 6) {
            address = memory_operand(z, &cost, 8);
            write8(z, address, cpu->gpr[r]);
            return cost + 7;
        }
        set_reg(z, y, reg(z, r));
        return cost + 4;
    }
    if (x == 2) {
        if (r == 6) {
            address = memory_operand(z, &cost, 8);
            alu(cpu, y, read8(z, address));
            return cost + 7;
        }
        alu(cpu, y, reg(z, r));
        return cost + 4;
    }
    if (x == 0) {
        switch (r) {
        case 0: {
            if (y == 0)
                return cost + 4;
            if (y == 1) {
                uint8_t saved_a = *a, saved_flags = cpu->flags;
                *a = cpu->a_alt;
                cpu->flags = cpu->flags_alt;
                cpu->a_alt = saved_a;
                cpu->flags_alt = saved_flags;
                return cost + 4;
            }
            int displacement = fetch(z);
            if (displacement >= 0x80)
                displacement -= 0x100;
            bool taken = y == 2 ? --cpu->gpr[B] != 0 : y == 3 || condition(cpu, y - 4);
            if (taken)
                cpu->pc = (uint16_t)(cpu->pc + displacement);
            if (y == 2)
                return cost + (taken ? 13 : 8);
            return cost + (taken ? 12 : 7);
        }
        case 1:
            if (!q) {
                set_pair(z, p, fetch16(z));
                return cost + 10;
            }
            set_hl(z, add16(cpu, hl(z), pair(z, p)));
            return cost + 11;
        case 2:
            if (p == 2) {
                address = fetch16(z);
                if (q)
                    set_hl(z, read16(z, address));
                else
                    write16(z, address, hl(z));
                return cost + 16;
            }
            address = p == 3 ? fetch16(z) : pair_at(cpu, 2 * p);
            if (q)
                *a = read8(z, address);
            else
                write8(z, address, *a);
            return cost + (p == 3 ? 13 : 7);
        case 3:
            set_pair(z, p, (uint16_t)(pair(z, p) + (q ? -1 : 1)));
            return cost + 6;
        case 4: case 5:
            if (y == 6) {
                address = memory_operand(z, &cost, 8);
                write8(z, address, increment(cpu, read8(z, address), r == 5));
                return cost + 11;
            }
            set_reg(z, y, increment(cpu, reg(z, y), r == 5));
            return cost + 4;
        case 6:
            if (y == 6) {
                address = memory_operand(z, &cost, 5);
                write8(z, address, fetch(z));
                return cost + 10;
            }
            set_reg(z, y, fetch(z));
            return cost + 7;
        default:
            accumulator(cpu, y);
            return cost + 4;
        }
    }
    switch (r) {
    case 0:
        if (!condition(cpu, y))
            return cost + 5;
        cpu->pc = pop(z);
        return cost + 11;
    case 1:
        if (!q) {
            uint16_t value = pop(z);
            if (p == 3) {
                *a = (uint8_t)(value >> 8);
                cpu->flags = (uint8_t)value;
            } else {
                set_pair(z, p, value);
            }
            return cost + 10;
        }
        if (p == 0) {
            cpu->pc = pop(z);
            return cost + 10;
        }
        if (p == 1) {
            for (unsigned i = 0; i < sizeof(cpu->gpr_alt); ++i) {
                uint8_t saved = cpu->gpr[i];
                cpu->gpr[i] = cpu->gpr_alt[i];
                cpu->gpr_alt[i] = saved;
            }
            return cost + 4;
        }
        if (p == 2) {
            cpu->pc = hl(z);
            return cost + 4;
        }
        cpu->sp = hl(z);
        return cost + 6;
    case 2:
        address = fetch16(z);
        if (condition(cpu, y))
            cpu->pc = address;
        return cost + 10;
    case 3:
        switch (y) {
        case 0: cpu->pc = fetch16(z); return cost + 10;
        case 1: return cost + execute_cb(z);
        case 2: /* The port write acknowledges the sound CPU interrupt. */
            (void)fetch(z);
            gs_sound_port_write(z->machine);
            return cost + 11;
        case 3:
            (void)fetch(z);
            *a = 0xff;
            return cost + 11;
        case 4: {
            uint16_t value = read16(z, cpu->sp);
            write16(z, cpu->sp, hl(z));
            set_hl(z, value);
            return cost + 19;
        }
        case 5: {
            uint16_t de = pair_at(cpu, D);
            set_pair_at(cpu, D, pair_at(cpu, H));
            set_pair_at(cpu, H, de);
            return cost + 4;
        }
        case 6:
            cpu->iff1 = cpu->iff2 = false;
            return cost + 4;
        default: /* EI accepts a pending IRQ after the following instruction. */
            cpu->iff1 = cpu->iff2 = true;
            cpu->ei_delay = true;
            return cost + 4;
        }
    case 4:
        address = fetch16(z);
        if (!condition(cpu, y))
            return cost + 10;
        push(z, cpu->pc);
        cpu->pc = address;
        return cost + 17;
    case 5:
        if (!q) {
            push(z, p == 3 ? (uint16_t)((unsigned)*a << 8 | cpu->flags) : pair(z, p));
            return cost + 11;
        }
        if (p == 0) {
            address = fetch16(z);
            push(z, cpu->pc);
            cpu->pc = address;
            return cost + 17;
        }
        return cost + execute_ed(z, start); /* DD and FD were consumed above. */
    case 6:
        alu(cpu, y, fetch(z));
        return cost + 7;
    default:
        push(z, cpu->pc);
        cpu->pc = (uint16_t)(y * 8);
        return cost + 11;
    }
}

void gs_sound_step(gs_machine *machine)
{
    gs_sound_cpu *cpu = &machine->run.sound;
    if (!cpu->enabled || machine->run.now < cpu->next || (machine->run.now & 1))
        return;
    z80 z = {machine, cpu, NULL};
    unsigned cost;
    bool can_irq = cpu->iff1 && !cpu->ei_delay;
    cpu->ei_delay = false;
    if (cpu->nmi) {
        cpu->nmi = false;
        cpu->halted = false;
        /* NMI clears IFF1 and leaves IFF2 for RETN, even on nested entry. */
        cpu->iff1 = false;
        push(&z, cpu->pc);
        cpu->pc = 0x66;
        cost = 11;
    } else if (cpu->irq && can_irq) {
        cpu->halted = false;
        cpu->iff1 = cpu->iff2 = false;
        push(&z, cpu->pc);
        /* The bus floats high: mode 0 executes RST 38h, like mode 1. */
        cpu->pc = cpu->interrupt_mode == 2 ?
            read16(&z, (uint16_t)((unsigned)cpu->i << 8 | 0xff)) : 0x38;
        cost = cpu->interrupt_mode == 2 ? 19 : 13;
    } else {
        if (cpu->halted)
            return;
        cost = execute(&z);
    }
    cpu->next = machine->run.now + 2u * cost;
}
