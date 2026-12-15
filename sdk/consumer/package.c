#include <libfuturo/libfuturo.h>
#include "digest.h"
#include "read-cart.h"

#include <inttypes.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

enum { WIDTH = 160, HEIGHT = 152, STRIDE = WIDTH * 3 + 1, AUDIO = 1602, FIRMWARE = 64 * 1024 };
static const char diagnostic[] = "geosatchel-ngpc-diagnostic-v1";
static const char package[] = "ngpc-package-boot";

static void put(uint8_t *at, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        at[i] = (uint8_t)(value >> (8 * i));
}

static uint8_t *build(const uint8_t *firmware, size_t firmware_size,
                      const uint8_t *cart, size_t cart_size, size_t *size)
{
    uint8_t *bytes = malloc(16 + firmware_size + cart_size);
    CHECK(bytes);
    memcpy(bytes, "GSPK", 4);
    put(bytes + 4, 1);
    put(bytes + 8, (uint32_t)firmware_size);
    put(bytes + 12, (uint32_t)cart_size);
    memcpy(bytes + 16, firmware, firmware_size);
    memcpy(bytes + 16 + firmware_size, cart, cart_size);
    *size = 16 + firmware_size + cart_size;
    return bytes;
}

static lf_status load(lf_instance *instance, const void *bytes, size_t size, const char *configuration)
{
    lf_load_request request = {sizeof(request), bytes, size, configuration};
    lf_load_result result = {.struct_size = sizeof(result)};
    return lf_load(instance, &request, &result);
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    lf_profile profile = {.struct_size = sizeof(profile)};
    CHECK(lf_get_profile(diagnostic, package, &profile) == LF_OK);
    CHECK(strcmp(profile.effective_configuration_id, package) == 0);
    CHECK(profile.max_content_bytes == 16 + FIRMWARE + 4 * 1024 * 1024);
    CHECK(profile.video_width == WIDTH && profile.max_work_units == 1);
    lf_profile unchanged = {.struct_size = sizeof(unchanged)};
    CHECK(lf_get_profile(diagnostic, NULL, &unchanged) == LF_OK);
    CHECK(strcmp(unchanged.effective_configuration_id, "ngpc-authored-reset") == 0);
    CHECK(unchanged.max_content_bytes == 512 * 1024);

    size_t firmware_size = 0, cart_size = 0, size = 0;
    uint8_t *firmware = read_cart(argv[1], FIRMWARE + 1, &firmware_size);
    uint8_t *cart = read_cart(argv[2], 4 * 1024 * 1024 + 1, &cart_size);
    CHECK(firmware && cart && firmware_size == FIRMWARE);
    uint8_t *good = build(firmware, firmware_size, cart, cart_size, &size);

    lf_create_options options = {sizeof(options), NULL, NULL, NULL};
    lf_instance *instance = NULL;
    CHECK(lf_create(diagnostic, &options, &instance) == LF_OK);
    /* Refusals leave the instance able to take a good package. */
    uint8_t *bad = malloc(size + 1);
    CHECK(bad);
    memcpy(bad, good, size);
    bad[size] = 0;
    CHECK(load(instance, bad, size + 1, package) == LF_INVALID_ARGUMENT); /* trailing byte */
    CHECK(load(instance, good, size - 1, package) == LF_INVALID_ARGUMENT); /* short cartridge */
    CHECK(load(instance, good, 15, package) == LF_INVALID_ARGUMENT);      /* no header */
    memcpy(bad, good, size);
    bad[0] = 'X';
    CHECK(load(instance, bad, size, package) == LF_INVALID_ARGUMENT);     /* magic */
    memcpy(bad, good, size);
    bad[4] = 2;
    CHECK(load(instance, bad, size, package) == LF_INVALID_ARGUMENT);     /* version */
    memcpy(bad, good, size);
    put(bad + 8, FIRMWARE - 1);
    CHECK(load(instance, bad, size, package) == LF_INVALID_ARGUMENT);     /* firmware size */
    memcpy(bad, good, size);
    put(bad + 12, (uint32_t)cart_size - 1);
    CHECK(load(instance, bad, size, package) == LF_INVALID_ARGUMENT);     /* length mismatch */
    CHECK(load(instance, good, profile.max_content_bytes + 1, package) == LF_LIMIT_EXCEEDED);
    CHECK(load(instance, good, size, "ngpc-other") == LF_UNSUPPORTED);
    CHECK(load(instance, cart, cart_size, NULL) == LF_UNSUPPORTED);       /* not a diagnostic image */
    free(bad);

    static uint8_t video[HEIGHT * STRIDE];
    static int16_t audio[AUDIO];
    lf_run_request request = {sizeof(request), 1, video, sizeof(video) - 1, STRIDE, audio, AUDIO};
    lf_run_result result = {.struct_size = sizeof(result)};
    CHECK(lf_advance(instance, &request, &result) == LF_INVALID_ARGUMENT); /* nothing loaded */
    CHECK(load(instance, good, size, package) == LF_OK);
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < 3; ++i) {
        lf_input input = {.struct_size = sizeof(input), .buttons = i ? 17 : 0};
        CHECK(lf_set_input(instance, &input) == LF_OK);
        CHECK(lf_advance(instance, &request, &result) == LF_OK);
        CHECK(result.video_valid && result.audio_valid && result.actual_units == 1);
        CHECK(result.audio_produced_samples == (i == 0 ? 1222u : i == 1 ? 1602u : 1600u));
        hash = gs_fingerprint(hash, video, STRIDE, audio, result.audio_produced_samples);
    }
    CHECK(lf_destroy(&instance) == LF_OK && !instance);
    free(good);
    free(firmware);
    free(cart);
    printf("package: digest=%016" PRIx64 "\n", hash);
    return 0;
}
