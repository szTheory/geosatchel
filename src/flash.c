#include "pocket.h"

#include <string.h>

enum { READ, UNLOCK_1, UNLOCK_2, PROGRAM, ERASE_1, ERASE_2, ERASE_BLOCK, IDENTIFY };
enum { UNLOCK_A = 0x5555, UNLOCK_B = 0x2aaa };

const uint8_t *gs_flash_image(const gs_machine *machine, size_t *bytes)
{
    if (!bytes)
        return NULL;
    *bytes = machine ? machine->cart_bytes : 0;
    return *bytes ? machine->cart : NULL;
}

gs_status gs_flash_restore(gs_machine *machine, const void *image, size_t bytes)
{
    if (!machine || !image)
        return GS_INVALID_ARGUMENT;
    if (!machine->cart_bytes)
        return GS_NO_CART;
    if (bytes != machine->cart_bytes)
        return GS_INVALID_ARGUMENT;
    memmove(machine->cart, image, bytes);
    memset(machine->flash_state, READ, sizeof(machine->flash_state));
    machine->flash_changed = false;
    return GS_OK;
}

uint32_t gs_flash_revision(const gs_machine *machine)
{
    return machine ? machine->flash_revision : 0;
}

bool gs_flash_changed(const gs_machine *machine)
{
    return machine && machine->flash_changed;
}

/* 32 Mbit cartridges carry two chips; smaller ones are a single chip. */
static size_t chip_bytes(const gs_machine *machine)
{
    return machine->cart_bytes < GS_CART_16MBIT_BYTES ?
        machine->cart_bytes : GS_CART_16MBIT_BYTES;
}

uint8_t gs_flash_read(const gs_machine *machine, size_t offset)
{
    size_t size = chip_bytes(machine), local = offset % size;
    /* Toshiba top-boot flash. ID mode leaves the array intact. */
    if (machine->flash_state[offset / size] == IDENTIFY) {
        uint8_t device = size == GS_CART_BYTES ? 0xab : size == GS_CART_8MBIT_BYTES ? 0x2c : 0x2f;
        const uint8_t id[] = {0x98, device, 0x02, 0x80};
        if (local < sizeof(id))
            return id[local];
        size_t top = size - 0x4000;
        if (local >= top && local - top < sizeof(id))
            return id[local - top];
    }
    return machine->cart[offset];
}

void gs_flash_mark_saved(gs_machine *machine)
{
    if (machine)
        machine->flash_changed = false;
}

static void erase(gs_machine *machine, size_t offset)
{
    size_t size = chip_bytes(machine);
    size_t first = offset & ~(size_t)0xffff;
    size_t last = first + 0x10000;
    const size_t top = offset / size * size + size - 0x10000;
    static const size_t top_boundaries[] = {0, 0x8000, 0xa000, 0xc000, 0x10000};
    if (offset >= top) {
        for (unsigned i = 1; i < sizeof(top_boundaries) / sizeof(top_boundaries[0]); ++i) {
            if (offset - top < top_boundaries[i]) {
                first = top + top_boundaries[i - 1];
                last = top + top_boundaries[i];
                break;
            }
        }
    }
    for (size_t i = first; i < last; ++i) {
        if (machine->cart[i] == 0xff)
            continue;
        memset(machine->cart + i, 0xff, last - i);
        machine->flash_changed = true;
        ++machine->flash_revision;
        break;
    }
}

void gs_flash_write(gs_machine *machine, size_t offset, uint8_t value)
{
    size_t size = chip_bytes(machine), local = offset % size;
    unsigned *chip = &machine->flash_state[offset / size];
    unsigned state = *chip;
    *chip = READ;
    if (state == PROGRAM) {
        if ((machine->cart[offset] & value) != machine->cart[offset]) {
            machine->flash_changed = true;
            ++machine->flash_revision;
        }
        machine->cart[offset] &= value;
        return;
    }
    if (value == 0xf0)
        return;
    switch (state) {
    case READ:
        if (local == UNLOCK_A && value == 0xaa)
            *chip = UNLOCK_1;
        break;
    case UNLOCK_1:
        if (local == UNLOCK_B && value == 0x55)
            *chip = UNLOCK_2;
        break;
    case UNLOCK_2:
        if (local == UNLOCK_A && value == 0x90)
            *chip = IDENTIFY;
        if (local == UNLOCK_A && value == 0xa0)
            *chip = PROGRAM;
        if (local == UNLOCK_A && value == 0x80)
            *chip = ERASE_1;
        break;
    case ERASE_1:
        if (local == UNLOCK_A && value == 0xaa)
            *chip = ERASE_2;
        break;
    case ERASE_2:
        if (local == UNLOCK_B && value == 0x55)
            *chip = ERASE_BLOCK;
        break;
    case ERASE_BLOCK:
        if (value == 0x30)
            erase(machine, offset);
        break;
    case IDENTIFY:
        *chip = IDENTIFY;
        break;
    }
}
