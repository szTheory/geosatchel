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
static const char original_configuration[] = "ngp-authored-diagnostic";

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

static const char media_identity[] = "geosatchel-ngpc-save-v1";
enum { CONSOLE = 16739, MEDIA_HEADER = 16 };

static unsigned first_pixel(lf_instance *instance, unsigned buttons, unsigned frames)
{
    static uint8_t video[HEIGHT * STRIDE];
    static int16_t audio[AUDIO];
    lf_run_request request = {sizeof(request), 1, video, sizeof(video) - 1, STRIDE, audio, AUDIO};
    lf_run_result result = {.struct_size = sizeof(result)};
    lf_input input = {.struct_size = sizeof(input), .buttons = buttons};
    CHECK(lf_set_input(instance, &input) == LF_OK);
    for (unsigned i = 0; i < frames; ++i)
        CHECK(lf_advance(instance, &request, &result) == LF_OK && result.actual_units == 1);
    return (unsigned)video[0] << 16 | (unsigned)video[1] << 8 | video[2];
}

static lf_instance *start(const uint8_t *bytes, size_t size)
{
    lf_create_options options = {sizeof(options), NULL, NULL, NULL};
    lf_instance *instance = NULL;
    CHECK(lf_create(diagnostic, &options, &instance) == LF_OK);
    CHECK(load(instance, bytes, size, package) == LF_OK);
    return instance;
}

/* The progress witness writes a flash byte when A is held for two calls. */
static void media(const uint8_t *firmware, const char *cart_path, size_t flash_offset)
{
    size_t cart_size = 0, size = 0;
    uint8_t *cart = read_cart(cart_path, 4 * 1024 * 1024 + 1, &cart_size);
    CHECK(cart);
    uint8_t *bytes = build(firmware, FIRMWARE, cart, cart_size, &size);
    uint32_t supported = 0;
    CHECK(lf_get_capability(diagnostic, package, LF_CAP_IN_MEMORY_MEDIA_COPY, &supported) == LF_OK &&
          supported == 1);
    supported = 1;
    CHECK(lf_get_capability(diagnostic, NULL, LF_CAP_IN_MEMORY_MEDIA_COPY, &supported) ==
          LF_UNSUPPORTED && supported == 0);

    size_t extent = MEDIA_HEADER + CONSOLE + cart_size;
    uint8_t *span = malloc(extent), *roundtrip = malloc(extent);
    CHECK(span && roundtrip);
    lf_media_info info = {.struct_size = sizeof(info)};
    lf_instance *instance = start(bytes, size);
    CHECK(lf_copy_media(instance, span, extent - 1, &info) == LF_BUFFER_TOO_SMALL);
    CHECK(lf_copy_media(instance, span, extent, &info) == LF_OK);
    CHECK(strcmp(info.identity, media_identity) == 0 && info.extent_bytes == extent);
    CHECK(info.guest_generation == 0 && memcmp(span, "GSSV", 4) == 0);
    CHECK(memcmp(span + MEDIA_HEADER + CONSOLE, cart, cart_size) == 0);
    CHECK(first_pixel(instance, 0, 2) == 0x000000);
    /* The authored BIOS sets the language at boot without touching flash. */
    CHECK(lf_copy_media(instance, span, extent, &info) == LF_OK);
    CHECK(info.guest_generation == 1);
    CHECK(memcmp(span + MEDIA_HEADER + CONSOLE, cart, cart_size) == 0);
    /* More than one second elapses, but natural clock ticks are not edits. */
    CHECK(first_pixel(instance, 0, 70) == 0x000000);
    CHECK(lf_copy_media(instance, span, extent, &info) == LF_OK && info.guest_generation == 1);
    CHECK(first_pixel(instance, 64, 2) == 0x000000);
    CHECK(lf_copy_media(instance, span, extent, &info) == LF_OK && info.guest_generation == 2);
    CHECK(first_pixel(instance, 64, 2) == 0x000000);
    CHECK(lf_copy_media(instance, span, extent, &info) == LF_OK && info.guest_generation == 2);
    CHECK(memcmp(span + MEDIA_HEADER + CONSOLE, cart, cart_size) == 0);

    /* A copy leaves the machine as it was, and holding A writes the flash. */
    CHECK(first_pixel(instance, 16, 2) == 0xff0000);
    CHECK(lf_copy_media(instance, span, extent, &info) == LF_OK);
    CHECK(info.guest_generation == 3);
    CHECK(span[MEDIA_HEADER + CONSOLE + flash_offset] == 0xfe && cart[flash_offset] != 0xfe);
    CHECK(lf_import_media(instance, media_identity, span, extent) == LF_INVALID_ARGUMENT);
    CHECK(lf_destroy(&instance) == LF_OK);

    /* Without the save the witness starts black; the save brings the record back. */
    instance = start(bytes, size);
    CHECK(first_pixel(instance, 0, 2) == 0x000000);
    CHECK(lf_destroy(&instance) == LF_OK);
    instance = start(bytes, size);
    CHECK(lf_import_media(instance, "other-identity", span, extent) == LF_UNSUPPORTED);
    CHECK(lf_import_media(instance, media_identity, span, extent - 1) == LF_INVALID_ARGUMENT);
    for (size_t offset = 0; offset < MEDIA_HEADER; ++offset) {
        memcpy(roundtrip, span, extent);
        roundtrip[offset] ^= 1;
        CHECK(lf_import_media(instance, media_identity, roundtrip, extent) == LF_INVALID_ARGUMENT);
    }
    memcpy(roundtrip, span, extent);
    roundtrip[8] = 1; /* says a console is stored, but the bytes are not one */
    memset(roundtrip + MEDIA_HEADER, 0, CONSOLE);
    CHECK(lf_import_media(instance, media_identity, roundtrip, extent) == LF_INVALID_ARGUMENT);
    /* Every refusal left the instance as loaded: still no record. */
    CHECK(lf_copy_media(instance, roundtrip, extent, &info) == LF_OK);
    CHECK(memcmp(roundtrip + MEDIA_HEADER + CONSOLE, cart, cart_size) == 0 && info.guest_generation == 0);
    CHECK(lf_import_media(instance, media_identity, span, extent) == LF_OK);
    CHECK(lf_copy_media(instance, roundtrip, extent, &info) == LF_OK);
    CHECK(info.guest_generation == 1);
    CHECK(memcmp(roundtrip + MEDIA_HEADER + CONSOLE, span + MEDIA_HEADER + CONSOLE, cart_size) == 0);
    CHECK(first_pixel(instance, 0, 2) == 0xff0000);
    CHECK(lf_destroy(&instance) == LF_OK);

    free(span);
    free(roundtrip);
    free(bytes);
    free(cart);
}

static void check_original_tone(const int16_t *audio, size_t frames, unsigned frame)
{
    unsigned edges = 0;
    size_t first = frames;
    int previous_sign = 0;
    for (size_t i = 0; i < frames; ++i) {
        int sign = (audio[2 * i] > 0) - (audio[2 * i] < 0);
        if (!sign)
            continue;
        if (first == frames)
            first = i;
        edges += previous_sign != 0 && sign != previous_sign;
        previous_sign = sign;
    }
    if (frame == 0) {
        CHECK(first == frames);
    } else {
        /* The 500 Hz square wave starts during the first VBlank. */
        CHECK(first < 16);
        CHECK(edges >= 15 && edges <= 17);
    }
}

static void original(const char *firmware_path, const char *cart_path)
{
    enum { CART = 512 * 1024 };
    const unsigned buttons[] = {0, 16, 16, 0, 0};
    const unsigned overlap[] = {0, 219, 219, 0, 0};
    const unsigned samples[] = {1222, 1602, 1600, 1602, 1602};
    lf_profile profile = {.struct_size = sizeof(profile)};
    CHECK(lf_get_profile(diagnostic, original_configuration, &profile) == LF_OK);
    CHECK(strcmp(profile.effective_configuration_id, original_configuration) == 0);
    CHECK(profile.max_content_bytes == 16 + FIRMWARE + CART);
    CHECK(profile.frame_rate_numerator == 6144000 && profile.frame_rate_denominator == 102485);
    CHECK(profile.video_width == WIDTH && profile.video_height == HEIGHT);
    CHECK(profile.audio_rate_numerator == 48000 && profile.audio_rate_denominator == 1);
    CHECK(profile.max_work_units == 1 && profile.audio_channels == 2);
    size_t firmware_size = 0, cart_size = 0, size = 0;
    uint8_t *firmware = read_cart(firmware_path, FIRMWARE + 1, &firmware_size);
    uint8_t *cart = read_cart(cart_path, CART + 1, &cart_size);
    CHECK(firmware && cart && firmware_size == FIRMWARE && cart_size == CART);
    uint8_t *bytes = build(firmware, firmware_size, cart, cart_size, &size);
    lf_create_options options = {sizeof(options), NULL, NULL, NULL};
    lf_instance *instance = NULL;
    CHECK(lf_create(diagnostic, &options, &instance) == LF_OK);
    CHECK(load(instance, bytes, size, original_configuration) == LF_OK);

    static uint8_t video[HEIGHT * STRIDE];
    static int16_t audio[AUDIO];
    lf_run_request request = {sizeof(request), 1, video, sizeof(video) - 1, STRIDE, audio, AUDIO};
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < sizeof(buttons) / sizeof(buttons[0]); ++i) {
        lf_input input = {.struct_size = sizeof(input), .buttons = buttons[i]};
        lf_run_result result = {.struct_size = sizeof(result)};
        CHECK(lf_set_input(instance, &input) == LF_OK);
        CHECK(lf_advance(instance, &request, &result) == LF_OK);
        CHECK(result.video_valid && result.audio_valid && result.actual_units == 1);
        CHECK(result.cumulative_units == i + 1 && result.sampled_buttons == buttons[i]);
        CHECK(result.audio_produced_samples == samples[i]);
        for (unsigned channel = 0; channel < 3; ++channel) {
            CHECK(video[32 * STRIDE + 32 * 3 + channel] == overlap[i]);
            CHECK(video[32 * STRIDE + 48 * 3 + channel] == 146);
            CHECK(video[channel] == 255);
        }
        check_original_tone(audio, samples[i] / 2, i);
        check_original_tone(audio + 1, samples[i] / 2, i);
        hash = gs_fingerprint(hash, video, STRIDE, audio, samples[i]);
        if (i == 0) {
            /* Wrong-model and malformed inputs must preserve the active run. */
            CHECK(load(instance, bytes, size, package) == LF_UNSUPPORTED);
            CHECK(load(instance, cart, cart_size, NULL) == LF_UNSUPPORTED);
            CHECK(load(instance, bytes, size - 1, original_configuration) == LF_INVALID_ARGUMENT);
            bytes[16 + FIRMWARE + 6] = 2;
            CHECK(load(instance, bytes, size, original_configuration) == LF_UNSUPPORTED);
            bytes[16 + FIRMWARE + 6] = 1;
        }
    }
    CHECK(lf_destroy(&instance) == LF_OK);
    free(bytes);
    free(cart);
    free(firmware);
    printf("original: digest=%016" PRIx64 "\n", hash);
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--original") == 0) {
        original(argv[2], argv[3]);
        return 0;
    }
    CHECK(argc == 3 || argc == 5);
    lf_profile profile = {.struct_size = sizeof(profile)};
    CHECK(lf_get_profile(diagnostic, package, &profile) == LF_OK);
    CHECK(strcmp(profile.effective_configuration_id, package) == 0);
    CHECK(profile.max_content_bytes == 16 + FIRMWARE + 4 * 1024 * 1024);
    CHECK(profile.video_width == WIDTH && profile.max_work_units == 1 && profile.behavior_revision == 2);
    lf_profile unchanged = {.struct_size = sizeof(unchanged)};
    CHECK(lf_get_profile(diagnostic, NULL, &unchanged) == LF_OK);
    CHECK(strcmp(unchanged.effective_configuration_id, "ngpc-authored-reset") == 0);
    CHECK(unchanged.max_content_bytes == 512 * 1024 && unchanged.behavior_revision == 1);

    size_t firmware_size = 0, cart_size = 0, size = 0;
    uint8_t *firmware = read_cart(argv[1], FIRMWARE + 1, &firmware_size);
    uint8_t *cart = read_cart(argv[2], 4 * 1024 * 1024 + 1, &cart_size);
    CHECK(firmware && cart && firmware_size == FIRMWARE);
    uint8_t *good = build(firmware, firmware_size, cart, cart_size, &size);
    uint8_t *firmware_copy = malloc(firmware_size);
    CHECK(firmware_copy);
    memcpy(firmware_copy, firmware, firmware_size);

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
    if (argc == 5)
        media(firmware_copy, argv[3], (size_t)strtoul(argv[4], NULL, 0));
    free(firmware_copy);
    printf("package: digest=%016" PRIx64 "\n", hash);
    return 0;
}
