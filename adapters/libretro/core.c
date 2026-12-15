#include "geosatchel.h"

#include <libretro.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef GS_RETRO_PERSISTENCE
#include "save.h"
static gs_save backing;
#endif

static retro_environment_t environment;
static retro_video_refresh_t video;
static retro_audio_sample_t audio;
static retro_audio_sample_batch_t audio_batch;
static retro_input_poll_t input_poll;
static retro_input_state_t input_state;
static gs_machine *machine;
static bool joypad = true;
static bool frame_failure_logged;

static void log_error(const char *message, int status)
{
    struct retro_log_callback logger = {0};
    if (environment && environment(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logger) && logger.log)
        logger.log(RETRO_LOG_ERROR, "geosatchel: %s (status %d)\n", message, status);
}

static void log_frame_failure(gs_status status, uint64_t tick)
{
    if (frame_failure_logged)
        return;
    frame_failure_logged = true;
    struct retro_log_callback logger = {0};
    if (!environment || !environment(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logger) || !logger.log)
        return;
    uint64_t frame = tick / GS_FRAME_TICKS + 1;
    gs_guest_fault fault;
    if (gs_get_guest_fault(machine, &fault)) {
        const char *cpu = fault.cpu == GS_CPU_TLCS900H ? "TLCS-900/H" : "Z80";
        logger.log(RETRO_LOG_ERROR, "geosatchel: frame failed status=%d frame=%" PRIu64
                   " tick=%" PRIu64 " cpu=%s pc=0x%06" PRIx32 " opcode=0x%02x\n",
                   status, frame, tick, cpu, fault.pc, (unsigned)fault.opcode);
    } else {
        logger.log(RETRO_LOG_ERROR, "geosatchel: frame failed status=%d frame=%" PRIu64
                   " tick=%" PRIu64 "\n", status, frame, tick);
    }
}

static const struct {
    unsigned id;
    uint32_t button;
    const char *description;
} controls[] = {
    {RETRO_DEVICE_ID_JOYPAD_UP, GS_UP, "Up"},
    {RETRO_DEVICE_ID_JOYPAD_DOWN, GS_DOWN, "Down"},
    {RETRO_DEVICE_ID_JOYPAD_LEFT, GS_LEFT, "Left"},
    {RETRO_DEVICE_ID_JOYPAD_RIGHT, GS_RIGHT, "Right"},
    {RETRO_DEVICE_ID_JOYPAD_A, GS_A, "A"},
    {RETRO_DEVICE_ID_JOYPAD_B, GS_B, "B"},
    {RETRO_DEVICE_ID_JOYPAD_SELECT, GS_OPTION, "Option"},
    /* Start is the button players reach for, so it is Option. Power sits on a
       shoulder button, away from the usual frontend quit and menu chords. */
    {RETRO_DEVICE_ID_JOYPAD_START, GS_OPTION, "Option"},
    {RETRO_DEVICE_ID_JOYPAD_R, GS_POWER, "Power"}
};

void retro_set_environment(retro_environment_t cb) { environment = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { video = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { audio = cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state = cb; }

unsigned retro_api_version(void)
{
    return RETRO_API_VERSION;
}

void retro_init(void)
{
    joypad = true;
}

void retro_deinit(void)
{
    retro_unload_game();
}

void retro_get_system_info(struct retro_system_info *info)
{
    *info = (struct retro_system_info){
        .library_name = "geosatchel",
        .library_version = "0.1.0-dev",
        .valid_extensions = "ngc"
    };
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
    *info = (struct retro_system_av_info){
        .geometry = {GS_WIDTH, GS_HEIGHT, GS_WIDTH, GS_HEIGHT, (float)GS_WIDTH / GS_HEIGHT},
        .timing = {(double)GS_CLOCK / GS_FRAME_TICKS, GS_AUDIO_RATE}
    };
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
    if (port == 0)
        joypad = device == RETRO_DEVICE_JOYPAD;
}

static gs_status load_external_firmware(gs_machine *candidate, const struct retro_game_info *game)
{
    const char *system_dir = NULL;
    static const char suffix[] = "/geosatchel-boot.bios";
    if (!environment(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_dir) ||
        !system_dir || !system_dir[0])
        return GS_NO_FIRMWARE;
    size_t length = strlen(system_dir);
    if (length > SIZE_MAX - sizeof(suffix))
        return GS_INVALID_ARGUMENT;
    char *path = malloc(length + sizeof(suffix));
    if (!path)
        return GS_INVALID_ARGUMENT;
    memcpy(path, system_dir, length);
    memcpy(path + length, suffix, sizeof(suffix));
    FILE *file = fopen(path, "rb");
    free(path);
    if (!file)
        return GS_NO_FIRMWARE;

    uint8_t *bytes = malloc(GS_FIRMWARE_BYTES + 1);
    if (!bytes) {
        fclose(file);
        return GS_INVALID_ARGUMENT;
    }
    size_t size = fread(bytes, 1, GS_FIRMWARE_BYTES + 1, file);
    int failed = ferror(file);
    fclose(file);
    gs_status status = failed ? GS_MALFORMED_FIRMWARE :
                                gs_load_color(candidate, bytes, size, game->data, game->size);
    free(bytes);
    return status;
}

bool retro_load_game(const struct retro_game_info *game)
{
    if (!game || !game->data || !environment)
        return false;
    gs_machine *candidate = gs_create();
    if (!candidate)
        return false;
    enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
    gs_status status = gs_load_diagnostic(candidate, game->data, game->size);
    bool raw = status == GS_MALFORMED_CART;
    if (raw)
        status = load_external_firmware(candidate, game);
    if (status != GS_OK) {
        log_error("cartridge load refused", status);
        gs_destroy(candidate);
        return false;
    }
#ifdef GS_RETRO_PERSISTENCE
    gs_save next = {0};
    const char *directory = NULL;
    if (raw && !environment(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &directory))
        directory = NULL;
    if (!gs_save_flush(&backing, machine) ||
        !gs_save_open(&next, directory, candidate, game->data, game->size)) {
        log_error("flash backing refused", 1);
        gs_save_close(&next);
        gs_destroy(candidate);
        return false;
    }
#endif
    if (!environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
#ifdef GS_RETRO_PERSISTENCE
        gs_save_close(&next);
#endif
        gs_destroy(candidate);
        return false;
    }
    static struct retro_input_descriptor descriptions[sizeof(controls) / sizeof(controls[0]) + 1];
    for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i)
        descriptions[i] = (struct retro_input_descriptor){
            0, RETRO_DEVICE_JOYPAD, 0, controls[i].id, controls[i].description
        };
    environment(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, descriptions);
#ifdef GS_RETRO_PERSISTENCE
    gs_save_close(&backing);
    backing = next;
#endif
    gs_destroy(machine);
    machine = candidate;
    frame_failure_logged = false;
    return true;
}

void retro_unload_game(void)
{
#ifdef GS_RETRO_PERSISTENCE
    if (!gs_save_flush(&backing, machine))
        log_error("flash backing write failed", 1);
    gs_save_close(&backing);
#endif
    gs_destroy(machine);
    machine = NULL;
}

void retro_reset(void)
{
    if (machine && gs_reset(machine) == GS_OK)
        frame_failure_logged = false;
}

void retro_run(void)
{
    if (!machine)
        return;
    uint32_t buttons = 0;
    if (input_poll)
        input_poll();
    if (joypad && input_state) {
        for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i) {
            if (input_state(0, RETRO_DEVICE_JOYPAD, 0, controls[i].id))
                buttons |= controls[i].button;
        }
    }
    gs_frame frame = {0};
    gs_status status = gs_run_frame(machine, buttons, &frame);
    if (status != GS_OK) {
        log_frame_failure(status, frame.ticks);
        if (video)
            video(NULL, GS_WIDTH, GS_HEIGHT, GS_WIDTH * sizeof(uint32_t));
        return;
    }
#ifdef GS_RETRO_PERSISTENCE
    if (!gs_save_flush(&backing, machine))
        log_error("flash backing write failed", 1);
#endif
    if (video) {
        static uint32_t pixels[GS_WIDTH * GS_HEIGHT];
        for (size_t i = 0; i < sizeof(pixels) / sizeof(pixels[0]); ++i) {
            const uint8_t *rgb = frame.rgb24 + 3 * i;
            pixels[i] = (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2];
        }
        video(pixels, GS_WIDTH, GS_HEIGHT, GS_WIDTH * sizeof(*pixels));
    }
    if (audio_batch)
        audio_batch(frame.stereo, frame.audio_frames);
    else if (audio)
        for (size_t i = 0; i < frame.audio_frames; ++i)
            audio(frame.stereo[2 * i], frame.stereo[2 * i + 1]);
}

unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t len) { (void)data; (void)len; return false; }
bool retro_unserialize(const void *data, size_t len) { (void)data; (void)len; return false; }
void retro_cheat_reset(void) {}
void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
    (void)index;
    (void)enabled;
    (void)code;
}
bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t count)
{
    (void)type;
    (void)info;
    (void)count;
    return false;
}
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
