#include "pocket.h"

#include <string.h>

enum { READ, UNLOCK_1, UNLOCK_2, PROGRAM, ERASE_1, ERASE_2, ERASE_BLOCK };
enum { UNLOCK_A = 0x5555, UNLOCK_B = 0x2aaa };

static void erase(gs_machine *machine, size_t offset)
{
    static const size_t top_boundaries[] = {0x70000, 0x78000, 0x7a000, 0x7c000, 0x80000};
    size_t first = offset & ~(size_t)0xffff;
    size_t last = first + 0x10000;
    if (offset >= top_boundaries[0]) {
        for (unsigned i = 1; i < sizeof(top_boundaries) / sizeof(top_boundaries[0]); ++i) {
            if (offset < top_boundaries[i]) {
                first = top_boundaries[i - 1];
                last = top_boundaries[i];
                break;
            }
        }
    }
    memset(machine->cart + first, 0xff, last - first);
}

void gs_flash_write(gs_machine *machine, size_t offset, uint8_t value)
{
    unsigned state = machine->flash_state;
    machine->flash_state = READ;
    if (state == PROGRAM) {
        machine->cart[offset] &= value;
        return;
    }
    if (value == 0xf0)
        return;
    switch (state) {
    case READ:
        if (offset == UNLOCK_A && value == 0xaa)
            machine->flash_state = UNLOCK_1;
        break;
    case UNLOCK_1:
        if (offset == UNLOCK_B && value == 0x55)
            machine->flash_state = UNLOCK_2;
        break;
    case UNLOCK_2:
        if (offset == UNLOCK_A && value == 0xa0)
            machine->flash_state = PROGRAM;
        if (offset == UNLOCK_A && value == 0x80)
            machine->flash_state = ERASE_1;
        break;
    case ERASE_1:
        if (offset == UNLOCK_A && value == 0xaa)
            machine->flash_state = ERASE_2;
        break;
    case ERASE_2:
        if (offset == UNLOCK_B && value == 0x55)
            machine->flash_state = ERASE_BLOCK;
        break;
    case ERASE_BLOCK:
        if (value == 0x30)
            erase(machine, offset);
        break;
    }
}
