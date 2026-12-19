#include "pocket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

/* A digest of the picture, sound and time of the next frames. */
static unsigned audio_seen;

static uint64_t play(gs_machine *machine, unsigned frames)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < frames; ++i) {
        gs_frame frame;
        CHECK(gs_run_frame(machine, i & 2 ? GS_A : 0, &frame) == GS_OK);
        audio_seen += frame.audio_frames;
        for (size_t p = 0; p < GS_WIDTH * GS_HEIGHT * 3; ++p)
            hash = (hash ^ frame.rgb24[p]) * UINT64_C(1099511628211);
        for (size_t s = 0; s < frame.audio_frames * 2; ++s)
            hash = (hash ^ (uint16_t)frame.stereo[s]) * UINT64_C(1099511628211);
        hash = (hash ^ frame.ticks) * UINT64_C(1099511628211);
    }
    return hash;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    static uint8_t cart[GS_CART_BYTES];
    FILE *file = fopen(argv[1], "rb");
    CHECK(file && fread(cart, 1, sizeof(cart), file) == sizeof(cart));
    fclose(file);

    gs_machine *machine = gs_create(), *other = gs_create();
    CHECK(machine && other && gs_state_bytes(machine) == 0);
    CHECK(gs_load_diagnostic(machine, cart, sizeof(cart)) == GS_OK);
    size_t bytes = gs_state_bytes(machine);
    uint8_t *state = malloc(bytes), *again = malloc(bytes);
    CHECK(state && again && bytes > sizeof(cart));
    play(machine, 3);
    CHECK(gs_state_save(machine, state, bytes - 1) == GS_INVALID_ARGUMENT);
    CHECK(gs_state_save(machine, state, bytes) == GS_OK);

    /* Loading replays exactly, here and in a second machine. */
    uint64_t first = play(machine, 8);
    CHECK(gs_state_load(machine, state, bytes) == GS_OK);
    CHECK(gs_state_save(machine, again, bytes) == GS_OK && memcmp(state, again, bytes) == 0);
    CHECK(play(machine, 8) == first);
    CHECK(gs_load_diagnostic(other, cart, sizeof(cart)) == GS_OK);
    CHECK(gs_state_load(other, state, bytes) == GS_OK && play(other, 8) == first);

    /* A content reload reproduces the fresh boot's picture, sound and time. */
    CHECK(gs_load_diagnostic(machine, cart, sizeof(cart)) == GS_OK);
    play(machine, 3);
    uint64_t fresh = play(machine, 8);
    CHECK(gs_load_diagnostic(machine, cart, sizeof(cart)) == GS_OK); /* content reload */
    play(machine, 3);
    CHECK(play(machine, 8) == fresh);
    /* The digest covers audio, and the reload baseline is the initial boot. */
    CHECK(audio_seen > 0);
    CHECK(fresh == first);

    /* A damaged, short or foreign state changes nothing. */
    CHECK(gs_state_save(machine, again, bytes) == GS_OK);
    static uint8_t before[1 << 20];
    CHECK(bytes <= sizeof(before));
    memcpy(before, again, bytes);
    const size_t damaged[] = {0, 5, 40, 100, bytes / 2, bytes - 1};
    for (size_t i = 0; i < sizeof(damaged) / sizeof(damaged[0]); ++i) {
        state[damaged[i]] ^= 1;
        CHECK(gs_state_load(machine, state, bytes) == GS_INVALID_ARGUMENT);
        state[damaged[i]] ^= 1;
    }
    CHECK(gs_state_load(machine, state, bytes - 1) == GS_INVALID_ARGUMENT);
    cart[0x20] ^= 1; /* a different cartridge header */
    CHECK(gs_load_diagnostic(other, cart, sizeof(cart)) == GS_OK);
    CHECK(gs_state_load(other, state, bytes) == GS_INVALID_ARGUMENT);
    cart[0x20] ^= 1;
    CHECK(gs_state_save(machine, again, bytes) == GS_OK && memcmp(before, again, bytes) == 0);

    /* The same header over different code is another revision. */
    cart[sizeof(cart) - 1] ^= 1;
    CHECK(gs_load_diagnostic(other, cart, sizeof(cart)) == GS_OK);
    CHECK(gs_state_load(other, state, bytes) == GS_INVALID_ARGUMENT);
    cart[sizeof(cart) - 1] ^= 1;

    /* A well-formed checksum over out-of-range fields is still refused. */
    unsigned char *fields[] = {
        &machine->run.psg.latch[0], &machine->run.psg.attenuation[3][1],
        (unsigned char *)&machine->run.main.halted
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        unsigned char kept = *fields[i];
        *fields[i] = 200;
        CHECK(gs_state_save(machine, again, bytes) == GS_OK);
        *fields[i] = kept;
        CHECK(gs_state_load(machine, again, bytes) == GS_INVALID_ARGUMENT);
    }

    /* Rolling flash back leaves it marked for writing, so a host's disk copy
       follows the machine. An unmoved cartridge stays clean. */
    CHECK(gs_state_load(machine, state, bytes) == GS_OK && !gs_flash_changed(machine));
    cart[sizeof(cart) - 1] ^= 1;
    CHECK(gs_flash_restore(machine, cart, sizeof(cart)) == GS_OK && !gs_flash_changed(machine));
    CHECK(gs_state_load(machine, state, bytes) == GS_OK && gs_flash_changed(machine));
    size_t flash_bytes = 0;
    CHECK(gs_flash_image(machine, &flash_bytes)[sizeof(cart) - 1] ==
          (cart[sizeof(cart) - 1] ^ 1));

    gs_destroy(machine);
    gs_destroy(other);
    free(state);
    free(again);
    puts("Save state replay, rejection and flash rollback passed.");
    return 0;
}
