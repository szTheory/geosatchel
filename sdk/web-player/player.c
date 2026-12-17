/* Adapted from the Apache-2.0 libfuturo web-player at the SDK pin. */
#include <libfuturo/libfuturo.h>
#include <emscripten/emscripten.h>
#include <stdint.h>
#include <string.h>

#define LFWEB_VIDEO_WIDTH 160U
#define LFWEB_VIDEO_HEIGHT 152U
#define LFWEB_VIDEO_STRIDE (LFWEB_VIDEO_WIDTH * 3U)
#define LFWEB_VIDEO_SIZE (LFWEB_VIDEO_STRIDE * LFWEB_VIDEO_HEIGHT)
#define LFWEB_RGBA_SIZE (LFWEB_VIDEO_WIDTH * LFWEB_VIDEO_HEIGHT * 4U)
#define LFWEB_AUDIO_CAPACITY 1602U
#define LFWEB_SUPPORTED_INPUT UINT32_C(127)
#define LFWEB_MAX_CONTENT_BYTES (16U + 65536U + 4194304U)
#define LFWEB_SAVE_OVERHEAD (16U + 16739U)

static const char profile_id[] = "geosatchel-ngpc-diagnostic-v1";
static const char config_id[] = "ngpc-package-boot";
static const char media_id[] = "geosatchel-ngpc-save-v1";

static lf_instance *lfweb_instance;
static lf_profile lfweb_profile;
static uint8_t lfweb_rgb_video[LFWEB_VIDEO_SIZE];
static uint8_t lfweb_rgba_video[LFWEB_RGBA_SIZE];
static int16_t lfweb_audio[LFWEB_AUDIO_CAPACITY];
static size_t lfweb_save_extent;

static int lfweb_profile_is_exact(void) {
  lfweb_profile = (lf_profile){.struct_size = sizeof(lfweb_profile)};
  if (lf_get_profile(profile_id, config_id, &lfweb_profile) != LF_OK) {
    return 0;
  }
  return lfweb_profile.profile_id != NULL &&
         strcmp(lfweb_profile.profile_id, profile_id) == 0 &&
         lfweb_profile.core_id != NULL &&
         strcmp(lfweb_profile.core_id, "geosatchel") == 0 &&
         lfweb_profile.build_id != NULL &&
         lfweb_profile.api_revision == 1U &&
         lfweb_profile.behavior_revision == 2U &&
         lfweb_profile.input_mask == LFWEB_SUPPORTED_INPUT &&
         lfweb_profile.max_work_units == 1U &&
         lfweb_profile.atomic_quantum_units == 1U &&
         lfweb_profile.max_guest_units == 1U &&
         lfweb_profile.max_overshoot_units == 0U &&
         lfweb_profile.time_unit == LF_TIME_FRAME &&
         lfweb_profile.input_sampling == LF_INPUT_AT_ADVANCE_START &&
         lfweb_profile.video_format == LF_VIDEO_RGB24 &&
         lfweb_profile.video_width == LFWEB_VIDEO_WIDTH &&
         lfweb_profile.video_height == LFWEB_VIDEO_HEIGHT &&
         lfweb_profile.video_bytes_per_pixel == 3U &&
         lfweb_profile.min_video_stride_bytes == LFWEB_VIDEO_STRIDE &&
         lfweb_profile.audio_encoding == LF_AUDIO_S16_NATIVE &&
         lfweb_profile.audio_layout == LF_AUDIO_INTERLEAVED &&
         lfweb_profile.audio_rate_numerator == 48000U &&
         lfweb_profile.audio_rate_denominator == 1U &&
         lfweb_profile.audio_channels == 2U &&
         lfweb_profile.max_audio_samples_per_call == LFWEB_AUDIO_CAPACITY &&
         lfweb_profile.media_extent_bytes == 0U &&
         lfweb_profile.max_content_bytes == LFWEB_MAX_CONTENT_BYTES &&
         lfweb_profile.frame_rate_numerator == 6144000U &&
         lfweb_profile.frame_rate_denominator == 102485U &&
         lfweb_profile.effective_configuration_id != NULL &&
         strcmp(lfweb_profile.effective_configuration_id,
                config_id) == 0;
}

static int lfweb_destroy_instance(void) {
  if (lfweb_instance != NULL) {
    if (lf_destroy(&lfweb_instance) != LF_OK || lfweb_instance != NULL) {
      return -1;
    }
  }
  lfweb_save_extent = 0U;
  return 0;
}

EMSCRIPTEN_KEEPALIVE int lfweb_player_create(void) {
  if (lfweb_destroy_instance() != 0) {
    return -4;
  }
  memset(&lfweb_profile, 0, sizeof(lfweb_profile));
  if (!lfweb_profile_is_exact()) {
    return -1;
  }
  uint32_t media_supported = 0U;
  uint32_t snapshot_supported = 1U;
  if (lf_get_capability(profile_id, config_id,
                        LF_CAP_IN_MEMORY_MEDIA_COPY,
                        &media_supported) != LF_OK ||
      media_supported != 1U ||
      lf_get_capability(profile_id, config_id, LF_CAP_SNAPSHOT,
                        &snapshot_supported) != LF_UNSUPPORTED ||
      snapshot_supported != 0U) {
    return -3;
  }
  return 0;
}

EMSCRIPTEN_KEEPALIVE int lfweb_player_load(const uint8_t *content,
                                            size_t content_bytes) {
  lf_load_request request;
  lf_load_result result;
  if (lfweb_destroy_instance() != 0) {
    return -4;
  }
  if (content == NULL || content_bytes == 0U ||
      content_bytes > LFWEB_MAX_CONTENT_BYTES ||
      !lfweb_profile_is_exact()) {
    return -1;
  }
  if (lf_create(profile_id, NULL, &lfweb_instance) != LF_OK ||
      lfweb_instance == NULL) {
    (void)lfweb_destroy_instance();
    return -2;
  }
  memset(&request, 0, sizeof(request));
  request.struct_size = sizeof(request);
  request.content_data = content;
  request.content_size_bytes = content_bytes;
  request.configuration_id = config_id;
  memset(&result, 0, sizeof(result));
  result.struct_size = sizeof(result);
  if (lf_load(lfweb_instance, &request, &result) != LF_OK ||
      result.loaded != 1U || result.content_size_bytes != content_bytes ||
      result.effective_configuration_id == NULL ||
      strcmp(result.effective_configuration_id,
             config_id) != 0) {
    (void)lfweb_destroy_instance();
    return -3;
  }
  lfweb_save_extent = LFWEB_SAVE_OVERHEAD + content_bytes - 16U - 65536U;
  return 0;
}

EMSCRIPTEN_KEEPALIVE size_t lfweb_player_save_extent(void) {
  return lfweb_save_extent;
}

EMSCRIPTEN_KEEPALIVE int lfweb_player_copy_save(uint8_t *destination, size_t bytes) {
  lf_media_info info = {.struct_size = sizeof(info)};
  if (!lfweb_instance || bytes != lfweb_save_extent ||
      lf_copy_media(lfweb_instance, destination, bytes, &info) != LF_OK ||
      info.extent_bytes != bytes || !info.identity || strcmp(info.identity, media_id) != 0) {
    return -1;
  }
  return 0;
}

EMSCRIPTEN_KEEPALIVE int lfweb_player_import_save(const uint8_t *source, size_t bytes) {
  if (!lfweb_instance || bytes != lfweb_save_extent) return -1;
  return lf_import_media(lfweb_instance, media_id, source, bytes) == LF_OK ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE int lfweb_player_advance(uint32_t buttons) {
  lf_input input;
  lf_run_request request;
  lf_run_result result;
  if (lfweb_instance == NULL || (buttons & ~LFWEB_SUPPORTED_INPUT) != 0U) {
    return -1;
  }
  memset(&input, 0, sizeof(input));
  input.struct_size = sizeof(input);
  input.buttons = buttons;
  if (lf_set_input(lfweb_instance, &input) != LF_OK) {
    return -2;
  }
  memset(lfweb_rgb_video, 0, sizeof(lfweb_rgb_video));
  memset(lfweb_audio, 0, sizeof(lfweb_audio));
  memset(&request, 0, sizeof(request));
  request.struct_size = sizeof(request);
  request.work_units = 1U;
  request.video_data = lfweb_rgb_video;
  request.video_capacity_bytes = sizeof(lfweb_rgb_video);
  request.video_stride_bytes = LFWEB_VIDEO_STRIDE;
  request.audio_data = lfweb_audio;
  request.audio_capacity_samples = LFWEB_AUDIO_CAPACITY;
  memset(&result, 0, sizeof(result));
  result.struct_size = sizeof(result);
  if (lf_advance(lfweb_instance, &request, &result) != LF_OK ||
      result.requested_units != 1U || result.actual_units != 1U ||
      result.overshoot_units != 0U || result.sampled_buttons != buttons ||
      result.stop_reason != LF_STOP_BUDGET_REACHED ||
      result.video_valid != 1U || result.audio_valid != 1U ||
      result.video_format != LF_VIDEO_RGB24 ||
      result.video_width != LFWEB_VIDEO_WIDTH ||
      result.video_height != LFWEB_VIDEO_HEIGHT ||
      result.video_stride_bytes != LFWEB_VIDEO_STRIDE ||
      result.video_extent_bytes != sizeof(lfweb_rgb_video) ||
      result.audio_encoding != LF_AUDIO_S16_NATIVE ||
      result.audio_layout != LF_AUDIO_INTERLEAVED ||
      result.audio_rate_numerator != 48000U ||
      result.audio_rate_denominator != 1U || result.audio_channels != 2U ||
      result.audio_produced_samples == 0U ||
      result.audio_produced_samples % 2U != 0U ||
      result.audio_produced_samples > LFWEB_AUDIO_CAPACITY) {
    return -3;
  }
  for (size_t i = 0U; i < (size_t)LFWEB_VIDEO_WIDTH * LFWEB_VIDEO_HEIGHT; ++i) {
    const size_t offset = i * 4U;
    memcpy(&lfweb_rgba_video[offset], &lfweb_rgb_video[i * 3U], 3U);
    lfweb_rgba_video[offset + 3U] = UINT8_C(0xFF);
  }
  return (int)result.audio_produced_samples;
}

EMSCRIPTEN_KEEPALIVE uintptr_t lfweb_player_video_buffer(void) {
  return (uintptr_t)lfweb_rgba_video;
}

EMSCRIPTEN_KEEPALIVE uintptr_t lfweb_player_audio_buffer(void) {
  return (uintptr_t)lfweb_audio;
}

EMSCRIPTEN_KEEPALIVE int lfweb_player_destroy(void) {
  return lfweb_destroy_instance();
}

int main(void) { return 0; }
