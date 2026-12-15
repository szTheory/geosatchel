/* The T6W28 tone generator and the two 8-bit DACs.

   The chip is an SN76489 with separate left and right register ports: three
   square waves and one noise source, each with a volume per side. The left
   port sets the three tone periods; the right port sets the noise source and
   the period it may use in place of its three fixed rates.

   Every period is a multiple of 32 system clocks, so the chip advances in
   steps of that length and each output sample averages four steps. */
#include "pocket.h"

enum {
    NOISE_EXTRA = 3, NOISE_WHITE = 4, LFSR_RESET = 0x4000,
    DAC_SCALE = 96, /* A full DAC swing is about six times one square wave. */
    DC_POLE = 32682  /* Q15; blocks the DAC's offset below about 20 Hz. */
};

/* Attenuation in 2 dB steps. */
static const int16_t levels[16] = {
    2048, 1627, 1292, 1026, 815, 648, 514, 409,
    325, 258, 205, 163, 129, 103, 82, 0
};

void gs_psg_reset(gs_machine *machine)
{
    gs_psg *psg = &machine->run.psg;
    *psg = (gs_psg){.lfsr = LFSR_RESET};
    for (unsigned voice = 0; voice < 4; ++voice)
        psg->attenuation[voice][0] = psg->attenuation[voice][1] = 15;
}

static void write_period(uint16_t *period, uint8_t data)
{
    if (data & 0x80)
        *period = (uint16_t)((*period & 0x3f0) | (data & 15));
    else
        *period = (uint16_t)((*period & 15) | ((data & 63) << 4));
}

/* side is 0 for the left port and 1 for the right. */
void gs_psg_write(gs_machine *machine, unsigned side, uint8_t data)
{
    gs_psg *psg = &machine->run.psg;
    if (data & 0x80)
        psg->latch[side] = (data >> 4) & 7;
    unsigned voice = psg->latch[side] >> 1;
    if (psg->latch[side] & 1) {
        psg->attenuation[voice][side] = data & 15;
    } else if (side == 0) {
        if (voice < 3)
            write_period(&psg->period[voice], data);
    } else if (voice == 2) {
        write_period(&psg->noise_period, data);
    } else if (voice == 3) {
        psg->noise_control = data & 7;
        psg->lfsr = LFSR_RESET;
    }
}

/* Steps between noise shifts. */
static unsigned noise_steps(const gs_psg *psg)
{
    unsigned select = psg->noise_control & 3u;
    if (select != NOISE_EXTRA)
        return 32u << select;
    return psg->noise_period ? 2u * psg->noise_period : 1u;
}

void gs_psg_step(gs_machine *machine)
{
    gs_psg *psg = &machine->run.psg;
    for (unsigned voice = 0; voice < 3; ++voice) {
        /* A new period takes effect when the current half wave ends. */
        if (psg->count[voice] > 1) {
            --psg->count[voice];
        } else {
            psg->count[voice] = psg->period[voice];
            psg->high[voice] = !psg->high[voice];
        }
    }
    if (psg->count[3] > 1) {
        --psg->count[3];
    } else {
        psg->count[3] = (uint16_t)noise_steps(psg);
        unsigned feedback = psg->lfsr;
        if (psg->noise_control & NOISE_WHITE)
            feedback ^= psg->lfsr >> 1;
        psg->lfsr = (uint16_t)((psg->lfsr >> 1) | ((feedback & 1u) << 14));
    }

    for (unsigned side = 0; side < 2; ++side) {
        for (unsigned voice = 0; voice < 3; ++voice) {
            /* Periods of eight steps or fewer are above hearing. */
            if (psg->period[voice] <= 8)
                continue;
            int level = levels[psg->attenuation[voice][side]];
            psg->sum[side] += psg->high[voice] ? level : -level;
        }
        int level = levels[psg->attenuation[3][side]];
        psg->sum[side] += (psg->lfsr & 1u) ? -level : level;
    }
}

void gs_audio_sample(gs_machine *machine, int16_t *stereo)
{
    gs_psg *psg = &machine->run.psg;
    bool on = machine->run.io[0xb8] == 0x55;
    for (unsigned side = 0; side < 2; ++side) {
        int tone = psg->sum[side] / (int)(SAMPLE_TICKS / PSG_TICKS);
        psg->sum[side] = 0;
        int input = machine->run.io[0xa2 + side] * DAC_SCALE;
        psg->blocked[side] = input - psg->input[side] +
                             psg->blocked[side] * DC_POLE / 32768;
        psg->input[side] = input;
        int value = (on ? tone : 0) + psg->blocked[side];
        stereo[side] = (int16_t)(value > 32767 ? 32767 : value < -32768 ? -32768 : value);
    }
}
