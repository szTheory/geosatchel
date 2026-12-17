#include <libfuturo/libfuturo.h>
#include "read-cart.h"

#include <inttypes.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

enum { WIDTH = 160, HEIGHT = 152, STRIDE = WIDTH * 3 + 1, AUDIO = 1602 };
static const char diagnostic[] = "geosatchel-ngpc-diagnostic-v1";

static uint64_t fingerprint(uint64_t hash, const uint8_t *video, const int16_t *audio, size_t samples)
{
    for (size_t y = 0; y < HEIGHT; ++y)
        for (size_t x = 0; x < WIDTH * 3; ++x)
            hash = (hash ^ video[y * STRIDE + x]) * UINT64_C(1099511628211);
    for (size_t i = 0; i < samples; ++i) {
        unsigned sample = (uint16_t)audio[i];
        hash = (hash ^ (sample & 255)) * UINT64_C(1099511628211);
        hash = (hash ^ (sample >> 8)) * UINT64_C(1099511628211);
    }
    return hash;
}

typedef struct { unsigned calls, live, fail_on; } allocations;

static void *allocate(void *context, size_t bytes)
{
    allocations *counts = context;
    if (++counts->calls == counts->fail_on)
        return NULL;
    void *allocation = malloc(bytes);
    if (allocation)
        ++counts->live;
    return allocation;
}

static void deallocate(void *context, void *allocation)
{
    allocations *counts = context;
    CHECK(counts->live > 0);
    --counts->live;
    free(allocation);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    lf_profile profile = {.struct_size = sizeof(profile)};
    CHECK(lf_get_profile("synthetic-v1", NULL, &profile) == LF_OK);
    CHECK(profile.video_width == 2);
    CHECK(lf_get_profile(diagnostic, "incorrect", &profile) == LF_UNSUPPORTED);
    CHECK(lf_get_profile(diagnostic, NULL, &profile) == LF_OK);
    CHECK(strcmp(profile.effective_configuration_id, "ngpc-authored-reset") == 0);
    CHECK(profile.video_width == WIDTH && profile.video_height == HEIGHT);
    CHECK(profile.video_format == LF_VIDEO_RGB24 && profile.audio_channels == 2);
    CHECK(profile.frame_rate_numerator == 6144000 && profile.frame_rate_denominator == 102485);
    CHECK(profile.audio_rate_numerator == 48000 && profile.audio_rate_denominator == 1);
    CHECK(profile.max_work_units == 1 && profile.atomic_quantum_units == 1);
    uint32_t supported = 0;
    CHECK(lf_get_capability(diagnostic, NULL, LF_CAP_AUDIO, &supported) == LF_OK && supported == 1);
    CHECK(lf_get_capability(diagnostic, NULL, LF_CAP_IN_MEMORY_MEDIA_COPY, &supported) ==
          LF_UNSUPPORTED && supported == 0);

    allocations counts = {0};
    lf_create_options options = {sizeof(options), allocate, deallocate, &counts};
    lf_instance *instance = NULL;
    for (unsigned i = 1; i <= 2; ++i) {
        counts = (allocations){.fail_on = i};
        CHECK(lf_create(diagnostic, &options, &instance) == LF_RESOURCE_EXHAUSTED);
        CHECK(!instance && counts.live == 0);
    }
    counts = (allocations){0};
    CHECK(lf_create(diagnostic, &options, &instance) == LF_OK);
    size_t size = 0;
    unsigned char *cart = read_cart(argv[1], profile.max_content_bytes + 1, &size);
    CHECK(cart && size == 512 * 1024);
    lf_load_request load = {sizeof(load), cart, size, NULL};
    lf_load_result loaded = {.struct_size = sizeof(loaded)};
    CHECK(lf_load(instance, &load, &loaded) == LF_OK && loaded.loaded == 1);
    load.content_size_bytes = size - 1;

    static uint8_t video[HEIGHT * STRIDE];
    static int16_t audio[AUDIO];
    memset(video, 0xa5, sizeof(video));
    lf_run_request request = {sizeof(request), 0, video, sizeof(video), STRIDE, audio, AUDIO};
    lf_run_result result = {.struct_size = sizeof(result)};
    CHECK(lf_advance(instance, &request, &result) == LF_OK && !result.actual_units);
    CHECK(!result.video_valid && !result.audio_valid && result.cumulative_units == 0);
    request.work_units = 2;
    CHECK(lf_advance(instance, &request, &result) == LF_LIMIT_EXCEEDED);
    request.work_units = 1;
    request.audio_capacity_samples = AUDIO - 1;
    CHECK(lf_advance(instance, &request, &result) == LF_BUFFER_TOO_SMALL);
    CHECK(video[0] == 0xa5 && audio[0] == 0 && result.cumulative_units == 0);
    request.audio_capacity_samples = AUDIO;
    request.video_stride_bytes = SIZE_MAX;
    CHECK(lf_advance(instance, &request, &result) == LF_INVALID_ARGUMENT);
    request.video_stride_bytes = STRIDE;
    request.video_capacity_bytes = sizeof(video) - 2;
    CHECK(lf_advance(instance, &request, &result) == LF_BUFFER_TOO_SMALL);
    request.video_capacity_bytes = sizeof(video) - 1;

    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < 3; ++i) {
        lf_input input = {.struct_size = sizeof(input), .buttons = i ? 17 : 0};
        CHECK(lf_set_input(instance, &input) == LF_OK);
        input.buttons = 128;
        CHECK(lf_set_input(instance, &input) == LF_INVALID_ARGUMENT);
        CHECK(lf_advance(instance, &request, &result) == LF_OK);
        CHECK(result.video_valid && result.audio_valid && result.actual_units == 1);
        CHECK(result.stop_reason == LF_STOP_BUDGET_REACHED && result.overshoot_units == 0);
        CHECK(result.video_extent_bytes == sizeof(video) - 1);
        CHECK(result.sampled_buttons == (i ? 17u : 0u) && result.cumulative_units == i + 1);
        /* The first unit ends before the first vblank, so it is short and silent. */
        CHECK(result.audio_produced_samples == (i == 0 ? 1222u : i == 1 ? 1602u : 1600u));
        for (size_t y = 0; y < HEIGHT; ++y)
            CHECK(video[y * STRIDE + WIDTH * 3] == 0xa5);
        const uint8_t *overlap = video + 32 * STRIDE + 32 * 3;
        /* A button set before a unit is read at the vblank that opens it. */
        CHECK(overlap[0] == (i ? 0 : 255) && overlap[1] == (i ? 255 : 0) && overlap[2] == 0);
        unsigned audible = 0;
        for (size_t n = 0; n < result.audio_produced_samples; ++n)
            audible += audio[n] != 0;
        CHECK(i == 0 || audible > 300);
        hash = fingerprint(hash, video, audio, result.audio_produced_samples);
        if (!i)
            CHECK(lf_load(instance, &load, &loaded) == LF_UNSUPPORTED && loaded.loaded == 0);
    }
    size_t snapshot = 0;
    lf_media_info media = {.struct_size = sizeof(media)};
    CHECK(lf_get_snapshot_size(instance, &snapshot) == LF_UNSUPPORTED);
    CHECK(lf_copy_media(instance, video, sizeof(video), &media) == LF_UNSUPPORTED);
    CHECK(lf_import_media(instance, "flash", video, sizeof(video)) == LF_UNSUPPORTED);
    CHECK(lf_destroy(&instance) == LF_OK && !instance && counts.live == 0);
    free(cart);
    printf("sdk: digest=%016" PRIx64 "\n", hash);
    return 0;
}
