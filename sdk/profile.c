#include "profile.h"
#include "pocket.h"

#include <string.h>

static const char configuration_id[] = "ngpc-authored-reset";
static const char package_id[] = LF_GEOSATCHEL_PACKAGE_CONFIGURATION;
/* A boot package is "GSPK", version, firmware bytes and cartridge bytes as
   little-endian 32-bit words, then the firmware, then the cartridge. */
enum {
    RGB_STRIDE = GS_WIDTH * 3, STEREO_SAMPLES = GS_MAX_AUDIO_FRAMES * 2,
    PACKAGE_HEADER = 16, PACKAGE_VERSION = 1,
    PACKAGE_MAX_BYTES = PACKAGE_HEADER + GS_FIRMWARE_BYTES + GS_CART_MAX_BYTES
};

struct lf_geosatchel_state {
    lf_deallocate_fn deallocate;
    void *context;
    uint64_t frames;
    uint32_t buttons;
    bool loaded;
    bool package;
    gs_machine machine;
};

static bool valid_configuration(const char *configuration)
{
    return configuration == NULL || strcmp(configuration, configuration_id) == 0 ||
           strcmp(configuration, package_id) == 0;
}

static bool is_package(const char *configuration)
{
    return configuration && strcmp(configuration, package_id) == 0;
}

static uint32_t word(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
           (uint32_t)bytes[3] << 24;
}

lf_status lf_geosatchel_profile(const char *configuration, lf_profile *out)
{
    if (!valid_configuration(configuration))
        return LF_UNSUPPORTED;
    bool package = is_package(configuration);
    *out = (lf_profile){
        .struct_size = sizeof(*out), .profile_id = LF_GEOSATCHEL_PROFILE,
        .core_id = "geosatchel", .build_id = GS_LIBFUTURO_BUILD_ID,
        .api_revision = 1, .behavior_revision = 1, .input_mask = GS_BUTTONS & ~GS_POWER,
        .max_work_units = 1, .max_guest_units = 1, .atomic_quantum_units = 1,
        .time_unit = LF_TIME_FRAME, .input_sampling = LF_INPUT_AT_ADVANCE_START,
        .video_format = LF_VIDEO_RGB24, .video_width = GS_WIDTH,
        .video_height = GS_HEIGHT, .video_bytes_per_pixel = 3,
        .min_video_stride_bytes = RGB_STRIDE,
        .audio_encoding = LF_AUDIO_S16_NATIVE, .audio_layout = LF_AUDIO_INTERLEAVED,
        .audio_rate_numerator = GS_AUDIO_RATE, .audio_rate_denominator = 1,
        .audio_channels = 2, .max_audio_samples_per_call = STEREO_SAMPLES,
        .max_content_bytes = package ? PACKAGE_MAX_BYTES : GS_CART_BYTES,
        .effective_configuration_id = package ? package_id : configuration_id,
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
    if (!valid_configuration(request->configuration_id))
        return LF_UNSUPPORTED;
    bool package = is_package(request->configuration_id);
    if (request->content_size_bytes > (package ? PACKAGE_MAX_BYTES : GS_CART_BYTES))
        return LF_LIMIT_EXCEEDED;
    gs_status status;
    if (package) {
        const uint8_t *bytes = request->content_data;
        size_t size = request->content_size_bytes;
        if (size < PACKAGE_HEADER || memcmp(bytes, "GSPK", 4) != 0 ||
            word(bytes + 4) != PACKAGE_VERSION)
            return LF_INVALID_ARGUMENT;
        size_t firmware = word(bytes + 8), cart = word(bytes + 12);
        if (firmware != GS_FIRMWARE_BYTES || cart > GS_CART_MAX_BYTES ||
            size != PACKAGE_HEADER + firmware + cart)
            return LF_INVALID_ARGUMENT;
        status = gs_load_color(&state->machine, bytes + PACKAGE_HEADER, firmware,
                               bytes + PACKAGE_HEADER + firmware, cart);
    } else {
        status = gs_load_diagnostic(&state->machine, request->content_data,
                                    request->content_size_bytes);
    }
    if (status != GS_OK)
        return LF_UNSUPPORTED;
    state->package = package;
    state->loaded = true;
    state->frames = 0;
    state->buttons = 0;
    out->loaded = 1;
    out->content_size_bytes = request->content_size_bytes;
    out->effective_configuration_id = package ? package_id : configuration_id;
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

    gs_frame frame;
    if (gs_run_frame(&state->machine, state->buttons, &frame) != GS_OK) {
        out->stop_reason = LF_STOP_CORE_HALTED;
        return LF_OK;
    }
    for (unsigned y = 0; y < GS_HEIGHT; ++y)
        memcpy(request->video_data + y * stride, frame.rgb24 + y * RGB_STRIDE, RGB_STRIDE);
    size_t samples = frame.audio_frames * 2;
    memcpy(request->audio_data, frame.stereo, samples * sizeof(*request->audio_data));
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
