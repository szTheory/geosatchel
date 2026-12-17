#ifndef GS_CONSUMER_DIGEST_H
#define GS_CONSUMER_DIGEST_H

#include <stddef.h>
#include <stdint.h>

/* FNV-1a over the visible RGB bytes of each row, then the stereo samples. */
static inline uint64_t gs_fingerprint(uint64_t hash, const uint8_t *video, size_t stride,
                                      const int16_t *audio, size_t samples)
{
    for (size_t y = 0; y < 152; ++y)
        for (size_t x = 0; x < 160 * 3; ++x)
            hash = (hash ^ video[y * stride + x]) * UINT64_C(1099511628211);
    for (size_t i = 0; i < samples; ++i) {
        unsigned sample = (uint16_t)audio[i];
        hash = (hash ^ (sample & 255)) * UINT64_C(1099511628211);
        hash = (hash ^ (sample >> 8)) * UINT64_C(1099511628211);
    }
    return hash;
}

#endif
