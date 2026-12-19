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

/* The integer mean of the side-0 squares over `samples` frames. The ordering
   of mean-square is the ordering of RMS, so no square root or libm is needed. */
static uint64_t mean_square(gs_machine *m, unsigned samples)
{
    int16_t stereo[2];
    uint64_t sum = 0;
    for (unsigned i = 0; i < samples; ++i) {
        step_sample(m, stereo);
        sum += (uint64_t)((int64_t)stereo[0] * stereo[0]);
    }
    return sum / samples;
}

/* Three 1 kHz tones plus white noise, with the chip enabled. */
static void tones(gs_machine *m)
{
    fresh(m);
    m->run.io[0xb8] = 0x55;
    for (unsigned voice = 0; voice < 3; ++voice) {
        gs_psg_write(m, 0, (uint8_t)(0x80 | voice << 5));
        gs_psg_write(m, 0, 6); /* period 96 */
    }
    gs_psg_write(m, 1, 0xe4); /* white noise */
}

/* AUDIO-02: loudness must not fall as attenuation rises from 15 (mute) to 0. */
static void loudness(gs_machine *m)
{
    tones(m);
    uint64_t previous = 0, loudest = 0;
    for (int step = 15; step >= 0; --step) {
        for (unsigned voice = 0; voice < 4; ++voice)
            attenuation(m, voice, (unsigned)step);
        uint64_t energy = mean_square(m, GS_AUDIO_RATE);
        CHECK(energy >= previous);
        previous = energy;
        if (step == 0)
            loudest = energy;
    }
    CHECK(loudest > 0);
}

/* AUDIO-02: at one attenuation, the DAC on/off path follows the same ordering. */
static void dac_pair(gs_machine *m)
{
    tones(m);
    for (unsigned voice = 0; voice < 4; ++voice)
        attenuation(m, voice, 0);
    uint64_t dac_off_ms = mean_square(m, GS_AUDIO_RATE);

    tones(m);
    for (unsigned voice = 0; voice < 4; ++voice)
        attenuation(m, voice, 0);
    m->run.io[0xa2] = m->run.io[0xa3] = 0xff;
    uint64_t dac_on_ms = mean_square(m, GS_AUDIO_RATE);

    CHECK(dac_off_ms > 0);
    /* Strict: equality would also hold if the DAC contributed nothing. */
    CHECK(dac_on_ms > dac_off_ms);
}

/* AUDIO-03: three tones plus noise plus both DACs stays under 90% of full
   scale (29491) without a limiter, and the fixture is not vacuous. */
static void full_mix(gs_machine *m)
{
    fresh(m);
    m->run.io[0xb8] = 0x55;
    for (unsigned voice = 0; voice < 3; ++voice) {
        gs_psg_write(m, 0, (uint8_t)(0x80 | voice << 5 | 6));
        gs_psg_write(m, 0, 0x10); /* period 0x106 */
        attenuation(m, voice, 0);
    }
    attenuation(m, 3, 0);      /* noise attenuation, left */
    gs_psg_write(m, 1, 0xf0);  /* noise attenuation, right */
    gs_psg_write(m, 1, 0xe0);  /* noise control 0 */
    m->run.io[0xa2] = m->run.io[0xa3] = 255;

    int16_t stereo[2];
    int peak = 0;
    for (unsigned i = 0; i < GS_AUDIO_RATE; ++i) {
        step_sample(m, stereo);
        int size = stereo[0] < 0 ? -stereo[0] : stereo[0];
        if (size > peak)
            peak = size;
    }
    CHECK(peak <= 29491);
    CHECK(peak > 28000);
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

    loudness(m);
    dac_pair(m);
    full_mix(m);

    gs_destroy(m);
    puts("Audio properties: passed.");
    return 0;
}
