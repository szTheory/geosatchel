#include "pocket.h"

#include <stddef.h>
#include <string.h>

/* A save state is the machine's mutable state followed by the cartridge's
   flash array. It is the raw in-memory layout, so it loads only into a build
   with the same layout: raise STATE_VERSION when gs_machine.run changes
   meaning without changing size. */
enum { STATE_VERSION = 1 };

typedef struct {
    uint8_t magic[4];
    uint32_t version, run_bytes, cart_bytes;
    uint64_t identity, checksum;
    uint32_t flash_state[2];
    uint32_t flash_changed, reserved;
} state_header;

/* FNV-1a over 64-bit words in four lanes. Run-ahead hashes the cartridge twice
   a frame, and independent lanes let the multiplies overlap. */
static uint64_t mix(uint64_t hash, const void *data, size_t bytes)
{
    const uint64_t prime = UINT64_C(1099511628211);
    const uint8_t *next = data;
    uint64_t lane[4] = {hash, hash + 1, hash + 2, hash + 3};
    for (; bytes >= 32; bytes -= 32, next += 32) {
        uint64_t word[4];
        memcpy(word, next, 32);
        for (unsigned i = 0; i < 4; ++i)
            lane[i] = (lane[i] ^ word[i]) * prime;
    }
    hash = lane[0];
    for (unsigned i = 1; i < 4; ++i)
        hash = (hash ^ lane[i]) * prime;
    for (; bytes; --bytes)
        hash = (hash ^ *next++) * prime;
    return hash;
}

uint64_t gs_state_identity(const gs_machine *machine)
{
    uint64_t hash = mix(UINT64_C(14695981039346656037), machine->firmware, GS_FIRMWARE_BYTES);
    return mix(hash, machine->cart, machine->cart_bytes) ^ machine->original_pocket;
}

/* A forged checksum must still not index past an array or leave a bool that is
   neither true nor false. */
static bool sound_fields(const state_header *header, const uint8_t *run)
{
#define AT(field) (offsetof(struct gs_machine, run.field) - offsetof(struct gs_machine, run))
    static const size_t flags[] = {
        AT(main.halted), AT(sound.enabled), AT(sound.halted), AT(sound.nmi), AT(sound.irq),
        AT(sound.iff1), AT(sound.iff2), AT(sound.ei_delay), AT(psg.high[0]), AT(psg.high[1]),
        AT(psg.high[2]), AT(timer3_output), AT(clock_written), AT(irq_pending),
        AT(sound_irq_pending), AT(power_nmi_pending), AT(power_on_requested)
    };
    for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i)
        if (run[flags[i]] > 1)
            return false;
    for (unsigned side = 0; side < 2; ++side) {
        if (run[AT(psg.latch) + side] > 7)
            return false;
        for (unsigned voice = 0; voice < 4; ++voice)
            if (run[AT(psg.attenuation) + voice * 2 + side] > 15)
                return false;
    }
#undef AT
    return header->flash_state[0] <= 7 && header->flash_state[1] <= 7;
}

static uint64_t checksum(const state_header *header, const void *run, const void *cart)
{
    state_header copy = *header;
    copy.checksum = 0;
    uint64_t hash = mix(UINT64_C(14695981039346656037), &copy, sizeof(copy));
    hash = mix(hash, run, header->run_bytes);
    return mix(hash, cart, header->cart_bytes);
}

size_t gs_state_bytes(const gs_machine *machine)
{
    if (!machine || !machine->cart_bytes)
        return 0;
    return sizeof(state_header) + sizeof(machine->run) + machine->cart_bytes;
}

gs_status gs_state_save(const gs_machine *machine, void *state, size_t bytes)
{
    if (!machine || !state)
        return GS_INVALID_ARGUMENT;
    if (!machine->cart_bytes)
        return GS_NO_CART;
    if (bytes < gs_state_bytes(machine))
        return GS_INVALID_ARGUMENT;
    state_header header = {
        .magic = {'G', 'S', 'S', 'T'}, .version = STATE_VERSION,
        .run_bytes = sizeof(machine->run), .cart_bytes = (uint32_t)machine->cart_bytes,
        .identity = machine->identity,
        .flash_state = {machine->flash_state[0], machine->flash_state[1]},
        .flash_changed = machine->flash_changed
    };
    header.checksum = checksum(&header, &machine->run, machine->cart);
    uint8_t *out = state;
    memcpy(out, &header, sizeof(header));
    memcpy(out + sizeof(header), &machine->run, sizeof(machine->run));
    memcpy(out + sizeof(header) + sizeof(machine->run), machine->cart, machine->cart_bytes);
    return GS_OK;
}

gs_status gs_state_load(gs_machine *machine, const void *state, size_t bytes)
{
    if (!machine || !state)
        return GS_INVALID_ARGUMENT;
    if (!machine->cart_bytes)
        return GS_NO_CART;
    if (bytes < gs_state_bytes(machine))
        return GS_INVALID_ARGUMENT;
    state_header header;
    memcpy(&header, state, sizeof(header));
    const uint8_t *run = (const uint8_t *)state + sizeof(header);
    const uint8_t *cart = run + sizeof(machine->run);
    if (memcmp(header.magic, "GSST", 4) != 0 || header.version != STATE_VERSION ||
        header.run_bytes != sizeof(machine->run) || header.cart_bytes != machine->cart_bytes ||
        header.identity != machine->identity ||
        header.checksum != checksum(&header, run, cart) || !sound_fields(&header, run))
        return GS_INVALID_ARGUMENT;
    /* The disk copy must follow the machine, so a cartridge that moves, or was
       already unsaved, stays marked for writing. */
    bool moved = memcmp(machine->cart, cart, machine->cart_bytes) != 0;
    memcpy(&machine->run, run, sizeof(machine->run));
    memcpy(machine->cart, cart, machine->cart_bytes);
    machine->flash_revision += moved;
    machine->flash_state[0] = header.flash_state[0];
    machine->flash_state[1] = header.flash_state[1];
    machine->flash_changed = machine->flash_changed || moved || header.flash_changed;
    return GS_OK;
}
