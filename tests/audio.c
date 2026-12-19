#include "pocket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

/* Reset the machine without gs_reset: it refuses to clear run before a
   cartridge is loaded, and these fixtures drive the PSG directly. */
static void fresh(gs_machine *m)
{
    memset(&m->run, 0, sizeof(m->run));
    gs_psg_reset(m);
}

/* One output sample spans four 32-clock PSG steps. */
static void step_sample(gs_machine *m, int16_t stereo[2])
{
    for (unsigned k = 0; k < SAMPLE_TICKS / PSG_TICKS; ++k)
        gs_psg_step(m);
    gs_audio_sample(m, stereo);
}

/* The odd latch selects attenuation; voice*2+1 is that latch. */
static void attenuation(gs_machine *m, unsigned voice, unsigned step)
{
    gs_psg_write(m, 0, (uint8_t)(0x80 | ((voice * 2 + 1) << 4) | (step & 15)));
}

/* Captures one second and requires every sample to be exactly zero. */
static void silence(gs_machine *m)
{
    int16_t stereo[2];
    for (unsigned i = 0; i < GS_AUDIO_RATE; ++i) {
        step_sample(m, stereo);
        CHECK(stereo[0] == 0 && stereo[1] == 0);
    }
}

int main(void)
{
    gs_machine *m = gs_create();
    CHECK(m);

    /* AUDIO-01: powered off, with nonzero DAC data and a halted main CPU. */
    fresh(m);
    m->run.io[0xb8] = m->run.io[0xb9] = 0xaa;
    m->run.io[0xa2] = m->run.io[0xa3] = 0xff;
    m->run.main.halted = true;
    silence(m);

    /* Booted with no channel writes; attenuation defaults to 15 (mute). */
    fresh(m);
    m->run.io[0xb8] = 0x55;
    silence(m);

    /* DAC off: the chip is in standby while the DAC registers hold data. */
    fresh(m);
    m->run.io[0xa2] = m->run.io[0xa3] = 0xff;
    silence(m);

    /* Volume zero: the chip is on but every voice is attenuated to 15. */
    fresh(m);
    m->run.io[0xb8] = 0x55;
    for (unsigned voice = 0; voice < 4; ++voice)
        attenuation(m, voice, 15);
    silence(m);

    gs_destroy(m);
    puts("Audio properties: passed.");
    return 0;
}
