#include "profile.h"
#include "pocket.h"

#include <string.h>

static const char configuration_id[] = "ngpc-authored-reset";
static const char package_id[] = LF_GEOSATCHEL_PACKAGE_CONFIGURATION;
static const char original_id[] = LF_GEOSATCHEL_ORIGINAL_CONFIGURATION;
static const char media_identity[] = "geosatchel-ngpc-save-v1";
/* A boot package is "GSPK", version, firmware bytes and cartridge bytes as
   little-endian 32-bit words, then the firmware, then the cartridge. */
enum {
    RGB_STRIDE = GS_WIDTH * 3, STEREO_SAMPLES = GS_MAX_AUDIO_FRAMES * 2,
    PACKAGE_HEADER = 16, PACKAGE_VERSION = 1,
    ORIGINAL_PACKAGE_BYTES = PACKAGE_HEADER + GS_FIRMWARE_BYTES + GS_CART_BYTES,
    PACKAGE_MAX_BYTES = PACKAGE_HEADER + GS_FIRMWARE_BYTES + GS_CART_MAX_BYTES,
    /* "GSSV", version, flags (bit 0: console state valid), flash bytes. */
    MEDIA_HEADER = 16, MEDIA_VERSION = 1, MEDIA_CONSOLE_VALID = 1
};

struct lf_geosatchel_state {
    lf_allocate_fn allocate;
    lf_deallocate_fn deallocate;
    void *context;
    uint64_t frames;
    uint32_t buttons;
    bool loaded;
    bool package;
    uint64_t generation;
    gs_machine machine;
};

static const char *configuration_for(const char *configuration)
{
    if (!configuration || strcmp(configuration, configuration_id) == 0)
        return configuration_id;
    if (strcmp(configuration, package_id) == 0)
        return package_id;
    if (strcmp(configuration, original_id) == 0)
        return original_id;
    return NULL;
}

static size_t max_content_bytes(const char *configuration)
{
    if (configuration == original_id)
        return ORIGINAL_PACKAGE_BYTES;
    return configuration == package_id ? PACKAGE_MAX_BYTES : GS_CART_BYTES;
}

static uint32_t word(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
           (uint32_t)bytes[3] << 24;
}

lf_status lf_geosatchel_profile(const char *configuration, lf_profile *out)
{
    const char *effective = configuration_for(configuration);
    if (!effective)
        return LF_UNSUPPORTED;
    *out = (lf_profile){
        .struct_size = sizeof(*out), .profile_id = LF_GEOSATCHEL_PROFILE,
        .core_id = "geosatchel", .build_id = GS_LIBFUTURO_BUILD_ID,
        .api_revision = 1, .behavior_revision = effective == package_id ? 2 : 1,
        .input_mask = GS_BUTTONS & ~GS_POWER,
        .max_work_units = 1, .max_guest_units = 1, .atomic_quantum_units = 1,
        .time_unit = LF_TIME_FRAME, .input_sampling = LF_INPUT_AT_ADVANCE_START,
        .video_format = LF_VIDEO_RGB24, .video_width = GS_WIDTH,
        .video_height = GS_HEIGHT, .video_bytes_per_pixel = 3,
        .min_video_stride_bytes = RGB_STRIDE,
        .audio_encoding = LF_AUDIO_S16_NATIVE, .audio_layout = LF_AUDIO_INTERLEAVED,
        .audio_rate_numerator = GS_AUDIO_RATE, .audio_rate_denominator = 1,
        .audio_channels = 2, .max_audio_samples_per_call = STEREO_SAMPLES,
        .media_extent_bytes = 0, /* the loaded cartridge sets it */
        .max_content_bytes = max_content_bytes(effective),
        .effective_configuration_id = effective,
        .frame_rate_numerator = GS_CLOCK, .frame_rate_denominator = GS_FRAME_TICKS
    };
    return LF_OK;
}

lf_status lf_geosatchel_create(lf_allocate_fn allocate, lf_deallocate_fn deallocate,
                              void *context, lf_geosatchel_state **out)
{
    lf_geosatchel_state *state = allocate(context, sizeof(*state));
    if (!state)
        return LF_RESOURCE_EXHAUSTED;
    memset(state, 0, sizeof(*state));
    state->allocate = allocate;
    state->deallocate = deallocate;
    state->context = context;
    *out = state;
    return LF_OK;
}

void lf_geosatchel_destroy(lf_geosatchel_state *state)
{
    state->deallocate(state->context, state);
}

lf_status lf_geosatchel_input(lf_geosatchel_state *state, const lf_input *input)
{
    if (input->struct_size != sizeof(*input) || (input->buttons & ~(uint32_t)(GS_BUTTONS & ~GS_POWER)))
        return LF_INVALID_ARGUMENT;
    state->buttons = input->buttons;
    return LF_OK;
}

lf_status lf_geosatchel_load(lf_geosatchel_state *state, const lf_load_request *request,
                            lf_load_result *out)
{
    *out = (lf_load_result){.struct_size = sizeof(*out)};
    if (!request || request->struct_size != sizeof(*request) ||
        !request->content_data || !request->content_size_bytes)
        return LF_INVALID_ARGUMENT;
    const char *effective = configuration_for(request->configuration_id);
    if (!effective)
        return LF_UNSUPPORTED;
    bool color_package = effective == package_id;
    if (request->content_size_bytes > max_content_bytes(effective))
        return LF_LIMIT_EXCEEDED;
    gs_status status;
    if (effective != configuration_id) {
        const uint8_t *bytes = request->content_data;
        size_t size = request->content_size_bytes;
        if (size < PACKAGE_HEADER || memcmp(bytes, "GSPK", 4) != 0 ||
            word(bytes + 4) != PACKAGE_VERSION)
            return LF_INVALID_ARGUMENT;
        size_t firmware = word(bytes + 8), cart = word(bytes + 12);
        if (firmware != GS_FIRMWARE_BYTES || cart > GS_CART_MAX_BYTES ||
            size != PACKAGE_HEADER + firmware + cart)
            return LF_INVALID_ARGUMENT;
        const uint8_t *rom = bytes + PACKAGE_HEADER;
        const uint8_t *image = rom + firmware;
        status = color_package ? gs_load_color(&state->machine, rom, firmware, image, cart) :
                                gs_load_original_diagnostic(&state->machine, rom, firmware,
                                                            image, cart);
        if (status == GS_OK && color_package) {
            /* The host has no clock or Power button here: start at a fixed
               date and switch on, as the libretro route does at launch. */
            gs_clock clock = {1999, 1, 1, 0, 0, 0};
            status = gs_set_clock(&state->machine, &clock);
            gs_power_on(&state->machine);
        }
    } else {
        status = gs_load_diagnostic(&state->machine, request->content_data,
                                    request->content_size_bytes);
    }
    if (status != GS_OK)
        return LF_UNSUPPORTED;
    state->package = color_package;
    state->generation = 0;
    state->loaded = true;
    state->frames = 0;
    state->buttons = 0;
    out->loaded = 1;
    out->content_size_bytes = request->content_size_bytes;
    out->effective_configuration_id = effective;
    return LF_OK;
}

lf_status lf_geosatchel_run(lf_geosatchel_state *state, const lf_run_request *request,
                           lf_run_result *out)
{
    *out = (lf_run_result){
        .struct_size = sizeof(*out), .stop_reason = LF_STOP_REJECTED,
        .cumulative_units = state->frames, .time_unit = LF_TIME_FRAME,
        .video_format = LF_VIDEO_RGB24, .video_width = GS_WIDTH, .video_height = GS_HEIGHT,
        .audio_encoding = LF_AUDIO_S16_NATIVE, .audio_layout = LF_AUDIO_INTERLEAVED,
        .audio_rate_numerator = GS_AUDIO_RATE, .audio_rate_denominator = 1, .audio_channels = 2
    };
    if (!request || request->struct_size != sizeof(*request))
        return LF_INVALID_ARGUMENT;
    out->requested_units = request->work_units;
    if (!state->loaded)
        return LF_INVALID_ARGUMENT;
    if (request->work_units > 1)
        return LF_LIMIT_EXCEEDED;
    if (request->work_units == 0) {
        out->stop_reason = LF_STOP_BUDGET_REACHED;
        return LF_OK;
    }

    size_t stride = request->video_stride_bytes;
    if (!request->video_data || !request->audio_data || stride < RGB_STRIDE ||
        stride > (SIZE_MAX - RGB_STRIDE) / (GS_HEIGHT - 1))
        return LF_INVALID_ARGUMENT;
    size_t extent = stride * (GS_HEIGHT - 1) + RGB_STRIDE;
    if (request->video_capacity_bytes < extent || request->audio_capacity_samples < STEREO_SAMPLES)
        return LF_BUFFER_TOO_SMALL;

    uint8_t settings_before[GS_CONSOLE_SETTINGS_BYTES];
    if (state->package)
        gs_console_settings(&state->machine, settings_before);
    gs_frame frame;
    if (gs_run_frame(&state->machine, state->buttons, &frame) != GS_OK) {
        out->stop_reason = LF_STOP_CORE_HALTED;
        return LF_OK;
    }
    for (unsigned y = 0; y < GS_HEIGHT; ++y)
        memcpy(request->video_data + y * stride, frame.rgb24 + y * RGB_STRIDE, RGB_STRIDE);
    size_t samples = frame.audio_frames * 2;
    memcpy(request->audio_data, frame.stereo, samples * sizeof(*request->audio_data));
    bool media_changed = gs_flash_changed(&state->machine);
    if (media_changed)
        gs_flash_mark_saved(&state->machine);
    if (state->package) {
        uint8_t settings_after[GS_CONSOLE_SETTINGS_BYTES];
        gs_console_settings(&state->machine, settings_after);
        media_changed |= state->machine.run.clock_written ||
                         memcmp(settings_before, settings_after, sizeof(settings_after)) != 0;
    }
    if (media_changed)
        ++state->generation;
    out->actual_units = 1;
    out->cumulative_units = ++state->frames;
    out->sampled_buttons = state->buttons;
    out->video_valid = 1;
    out->audio_valid = 1;
    out->video_stride_bytes = stride;
    out->video_extent_bytes = extent;
    out->audio_produced_samples = samples;
    out->stop_reason = LF_STOP_BUDGET_REACHED;
    return LF_OK;
}

bool lf_geosatchel_media_supported(const char *configuration)
{
    return configuration_for(configuration) == package_id;
}

static size_t media_extent(const lf_geosatchel_state *state)
{
    size_t flash = 0;
    (void)gs_flash_image(&state->machine, &flash);
    return MEDIA_HEADER + GS_CONSOLE_BYTES + flash;
}

static void put_word(uint8_t *at, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        at[i] = (uint8_t)(value >> (8 * i));
}

/* The save is the cartridge's flash and, when the console can be switched off
   on a copy of the machine, its settings and clock. The running machine is not
   touched. A console that will not switch off is left out of the span. */
lf_status lf_geosatchel_copy_media(lf_geosatchel_state *state, uint8_t *destination,
                                  size_t capacity_bytes, lf_media_info *out)
{
    if (!out || out->struct_size != sizeof(*out) || !destination)
        return LF_INVALID_ARGUMENT;
    if (!state->loaded || !state->package)
        return LF_UNSUPPORTED;
    size_t extent = media_extent(state);
    if (capacity_bytes < extent)
        return LF_BUFFER_TOO_SMALL;
    size_t flash_bytes = 0;
    const uint8_t *flash = gs_flash_image(&state->machine, &flash_bytes);
    uint32_t flags = 0;
    uint8_t *console = destination + MEDIA_HEADER;
    memset(console, 0, GS_CONSOLE_BYTES);
    gs_machine *copy = state->allocate(state->context, sizeof(*copy));
    if (!copy)
        return LF_RESOURCE_EXHAUSTED;
    memcpy(copy, &state->machine, sizeof(*copy));
    if (gs_power_off(copy) == GS_OK && gs_console_save(copy, console, GS_CONSOLE_BYTES) == GS_OK)
        flags |= MEDIA_CONSOLE_VALID;
    else
        memset(console, 0, GS_CONSOLE_BYTES);
    state->deallocate(state->context, copy);
    memcpy(destination, "GSSV", 4);
    put_word(destination + 4, MEDIA_VERSION);
    put_word(destination + 8, flags);
    put_word(destination + 12, (uint32_t)flash_bytes);
    memcpy(console + GS_CONSOLE_BYTES, flash, flash_bytes);
    *out = (lf_media_info){
        .struct_size = sizeof(*out), .identity = media_identity,
        .extent_bytes = extent, .guest_generation = state->generation
    };
    return LF_OK;
}

/* Allowed after a package load and before the first guest work. A rejected
   span changes nothing; an accepted one restores the console, swaps in the
   flash and asks for power, so the firmware starts the cartridge directly. */
lf_status lf_geosatchel_import_media(lf_geosatchel_state *state, const char *identity,
                                    const uint8_t *source, size_t extent_bytes)
{
    if (!identity || identity[0] == '\0' || !source || !extent_bytes)
        return LF_INVALID_ARGUMENT;
    if (!state->loaded)
        return LF_INVALID_ARGUMENT;
    if (!state->package)
        return LF_UNSUPPORTED;
    if (state->frames)
        return LF_INVALID_ARGUMENT;
    if (strcmp(identity, media_identity) != 0)
        return LF_UNSUPPORTED;
    if (extent_bytes != media_extent(state) || memcmp(source, "GSSV", 4) != 0 ||
        word(source + 4) != MEDIA_VERSION || (word(source + 8) & ~(uint32_t)MEDIA_CONSOLE_VALID) ||
        word(source + 12) != extent_bytes - MEDIA_HEADER - GS_CONSOLE_BYTES)
        return LF_INVALID_ARGUMENT;
    const uint8_t *console = source + MEDIA_HEADER;
    if ((word(source + 8) & MEDIA_CONSOLE_VALID) &&
        gs_console_restore(&state->machine, console, GS_CONSOLE_BYTES) != GS_OK)
        return LF_INVALID_ARGUMENT;
    if (gs_flash_restore(&state->machine, console + GS_CONSOLE_BYTES,
                         extent_bytes - MEDIA_HEADER - GS_CONSOLE_BYTES) != GS_OK)
        return LF_INVALID_ARGUMENT;
    if (word(source + 8) & MEDIA_CONSOLE_VALID)
        gs_power_on(&state->machine);
    ++state->generation;
    return LF_OK;
}
