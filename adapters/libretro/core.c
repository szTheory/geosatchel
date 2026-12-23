#include "geosatchel.h"

#include <libretro.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef GS_RETRO_PERSISTENCE
#include "save.h"
static gs_save backing;
static gs_console_file console_file;
/* How save states change what may be written. Run-ahead writes flash in frames
   it then throws away, so once states are in use a write waits until flash has
   been still for SETTLE_CALLS. */
enum { SETTLE_CALLS = 60 };
static struct {
    bool states, secondary, backed_up;
    uint32_t revision;
    unsigned still;
} persistence;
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
static bool audio_short_logged;

enum { NO_BUTTON = 16 };

static struct {
    bool external; /* separately supplied firmware */
    bool console_memory, auto_power, resumed;
    /* Why the saved console was refused: a file written by other firmware, or
       one that failed a format check. Both keep_console without re-keying it. */
    bool console_foreign, console_damaged;
    bool fixed_clock;
    int language; /* -1 keeps what the firmware was told */
    unsigned power_id;
    uint8_t state[GS_CONSOLE_BYTES];
} session;

static const struct retro_variable variables[] = {
    {"geosatchel_console_memory", "Remember console settings; enabled|disabled"},
    {"geosatchel_auto_power", "Power on at launch; enabled|disabled"},
    {"geosatchel_clock", "Console clock at launch; host|fixed"},
    {"geosatchel_language", "Console language; firmware|english|japanese"},
    {"geosatchel_power_button", "Pocket Power button; r3|l3|r2|l2|r|l|select|disabled"},
    {NULL, NULL}
};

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

static void log_short_audio(size_t consumed, size_t offered)
{
    if (audio_short_logged)
        return;
    audio_short_logged = true;
    struct retro_log_callback logger = {0};
    if (!environment || !environment(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logger) || !logger.log)
        return;
    logger.log(RETRO_LOG_WARN, "geosatchel: short return offered=%zu consumed=%zu\n",
               offered, consumed);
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
    {RETRO_DEVICE_ID_JOYPAD_B, GS_B, "B"}
};

static bool option_is(const char *key, const char *value)
{
    struct retro_variable variable = {key, NULL};
    return environment(RETRO_ENVIRONMENT_GET_VARIABLE, &variable) && variable.value &&
           strcmp(variable.value, value) == 0;
}

static unsigned power_button(void)
{
    static const struct {
        const char *name;
        unsigned id;
    } choices[] = {
        {"l3", RETRO_DEVICE_ID_JOYPAD_L3}, {"r2", RETRO_DEVICE_ID_JOYPAD_R2},
        {"l2", RETRO_DEVICE_ID_JOYPAD_L2}, {"r", RETRO_DEVICE_ID_JOYPAD_R},
        {"l", RETRO_DEVICE_ID_JOYPAD_L}, {"select", RETRO_DEVICE_ID_JOYPAD_SELECT},
        {"disabled", NO_BUTTON}
    };
    for (size_t i = 0; i < sizeof(choices) / sizeof(choices[0]); ++i)
        if (option_is("geosatchel_power_button", choices[i].name))
            return choices[i].id;
    return RETRO_DEVICE_ID_JOYPAD_R3;
}

static void describe_controls(void)
{
    static struct retro_input_descriptor list[sizeof(controls) / sizeof(controls[0]) + 3];
    size_t count = 0;
    for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i)
        list[count++] = (struct retro_input_descriptor){
            0, RETRO_DEVICE_JOYPAD, 0, controls[i].id, controls[i].description
        };
    list[count++] = (struct retro_input_descriptor){
        0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Option"
    };
    if (session.power_id != NO_BUTTON)
        list[count++] = (struct retro_input_descriptor){
            0, RETRO_DEVICE_JOYPAD, 0, session.power_id, "Power"
        };
    list[count] = (struct retro_input_descriptor){0};
    environment(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, list);
}

/* Restores the console, sets what the options ask for and switches it on. */
static void start_console(gs_machine *target)
{
    if (!session.external)
        return;
    if (session.resumed &&
        gs_console_restore(target, session.state, sizeof(session.state)) != GS_OK) {
        session.resumed = false;
        /* The loader accepted the file but its state did not restore. Treat it
           as damaged so keep_console preserves it in .bak before any overwrite
           rather than silently re-keying the owner's file. */
        session.console_damaged = true;
        log_error("saved console refused", GS_BAD_CONSOLE_STATE);
    }
    gs_clock clock = {1999, 1, 1, 0, 0, 0};
    if (!session.fixed_clock) {
        time_t now = time(NULL);
        const struct tm *local = now == (time_t)-1 ? NULL : localtime(&now);
        if (local)
            clock = (gs_clock){
                (uint16_t)(local->tm_year + 1900), (uint8_t)(local->tm_mon + 1),
                (uint8_t)local->tm_mday, (uint8_t)local->tm_hour, (uint8_t)local->tm_min,
                (uint8_t)(local->tm_sec > 59 ? 59 : local->tm_sec)
            };
    }
    if (gs_set_clock(target, &clock) != GS_OK)
        log_error("host clock is outside the console's years", GS_INVALID_ARGUMENT);
    if (session.resumed && session.language >= 0)
        (void)gs_set_language(target, (gs_language)session.language);
    if (session.auto_power)
        gs_power_on(target);
}

/* Switches the console off the way an owner would, then keeps it. */
static void keep_console(void)
{
#ifdef GS_RETRO_PERSISTENCE
    static uint8_t state[GS_CONSOLE_BYTES];
    if (!machine || !session.external || !session.console_memory || !console_file.path ||
        persistence.secondary)
        return;
    gs_status status = gs_power_off(machine);
    if (status == GS_OK)
        status = gs_console_save(machine, state, sizeof(state));
    if (status != GS_OK) {
        log_error("console did not power off; keeping the previous settings", status);
        return;
    }
    /* A console written by other firmware is the owner's; never re-key it, and
       do not log a second refusal (the load already logged once). */
    if (session.console_foreign)
        return;
    /* A damaged console is preserved before its replacement is written. If it
       cannot be preserved, refuse the store and keep what is on disk. */
    if (session.console_damaged &&
        !gs_console_backup(console_file.path, console_file.directory)) {
        log_error("console settings backup failed; keeping the previous settings", 1);
        return;
    }
    if (!gs_console_store(&console_file, state))
        log_error("console settings write failed", 1);
#endif
}

#ifdef GS_RETRO_PERSISTENCE
static void flush_settled(void)
{
    if (persistence.secondary)
        return;
    if (persistence.states) {
        uint32_t revision = gs_flash_revision(machine);
        if (revision != persistence.revision) {
            persistence.revision = revision;
            persistence.still = 0;
        }
        if (persistence.still < SETTLE_CALLS) {
            ++persistence.still;
            return;
        }
    }
    if (!gs_save_flush(&backing, machine))
        log_error("flash backing write failed", 1);
}

/* Before a load the player asked for, keep a copy of what it may overwrite.
   Run-ahead and netplay rewinds are not the player's loads. */
static bool prepare_load(void)
{
    int context = RETRO_SAVESTATE_CONTEXT_NORMAL;
    if (!environment(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context))
        context = RETRO_SAVESTATE_CONTEXT_NORMAL;
    persistence.states = true;
    if (context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY)
        persistence.secondary = true; /* the primary instance owns the files */
    if (context != RETRO_SAVESTATE_CONTEXT_NORMAL || persistence.backed_up)
        return true;
    persistence.backed_up = gs_save_flush(&backing, machine) &&
                            gs_save_backup(backing.path, backing.directory) &&
                            gs_save_backup(console_file.path, console_file.directory);
    if (!persistence.backed_up)
        log_error("state not loaded: could not back up the current save", 1);
    return persistence.backed_up;
}
#endif

void retro_set_environment(retro_environment_t cb)
{
    environment = cb;
    cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void *)variables);
}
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
        .library_version = gs_version(),
        .valid_extensions = "ngc|ngp"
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

static gs_status load_external_firmware(gs_machine *candidate, const struct retro_game_info *game,
                                        uint8_t **firmware, size_t *firmware_bytes)
{
    const char *system_dir = NULL;
    static const char suffix[] = "/" GS_FIRMWARE_NAME;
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
    if (status != GS_OK) {
        free(bytes);
        return status;
    }
    *firmware = bytes;
    *firmware_bytes = size;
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
    uint8_t *firmware = NULL;
    size_t firmware_bytes = 0;
    if (raw)
        status = load_external_firmware(candidate, game, &firmware, &firmware_bytes);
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
    if ((!persistence.secondary && !gs_save_flush(&backing, machine)) ||
        !gs_save_open(&next, directory, candidate, game->data, game->size)) {
        log_error("flash backing refused", 1);
        gs_save_close(&next);
        gs_destroy(candidate);
        free(firmware);
        return false;
    }
#endif
    if (!environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
#ifdef GS_RETRO_PERSISTENCE
        gs_save_close(&next);
#endif
        gs_destroy(candidate);
        free(firmware);
        return false;
    }
#ifdef GS_RETRO_PERSISTENCE
    gs_save_close(&backing);
    backing = next;
    memset(&persistence, 0, sizeof(persistence));
#endif
    gs_destroy(machine);
    machine = candidate;
    frame_failure_logged = false;
    audio_short_logged = false;

    session.external = raw;
    session.console_memory = !option_is("geosatchel_console_memory", "disabled");
    session.auto_power = !option_is("geosatchel_auto_power", "disabled");
    session.fixed_clock = option_is("geosatchel_clock", "fixed");
    session.language = option_is("geosatchel_language", "english") ? GS_LANGUAGE_ENGLISH :
                       option_is("geosatchel_language", "japanese") ? GS_LANGUAGE_JAPANESE : -1;
    session.power_id = power_button();
    session.resumed = false;
    session.console_foreign = false;
    session.console_damaged = false;
#ifdef GS_RETRO_PERSISTENCE
    gs_console_close(&console_file);
    if (raw && session.console_memory) {
        if (!gs_console_open(&console_file, directory, firmware, firmware_bytes)) {
            log_error("console settings unavailable", 1);
        } else {
            gs_console_read found = gs_console_load(&console_file, session.state);
            if (found == GS_CONSOLE_FOREIGN) {
                session.console_foreign = true;
                log_error("saved console refused; starting from setup", GS_BAD_CONSOLE_STATE);
            } else if (found == GS_CONSOLE_DAMAGED) {
                session.console_damaged = true;
                log_error("saved console refused; starting from setup", GS_BAD_CONSOLE_STATE);
            }
            session.resumed = found == GS_CONSOLE_READ;
        }
    }
#endif
    free(firmware);
    describe_controls();
    start_console(machine);
    return true;
}

void retro_unload_game(void)
{
    /* Powering off lets the game write its own save, so flush afterwards. */
    keep_console();
#ifdef GS_RETRO_PERSISTENCE
    if (!persistence.secondary && !gs_save_flush(&backing, machine))
        log_error("flash backing write failed", 1);
    gs_save_close(&backing);
    gs_console_close(&console_file);
#endif
    gs_destroy(machine);
    machine = NULL;
}

void retro_reset(void)
{
#ifdef GS_RESET_MUTATION
    /* The deliberate old behavior: zero RAM, then restore the launch-time
       console. The reset proofs must fail against this build. */
    if (machine && gs_reset(machine) == GS_OK) {
        frame_failure_logged = false;
        audio_short_logged = false;
        start_console(machine);
    }
#else
    /* A reset keeps the play-time RAM and clock and starts the CPU at the
       reset vector, so there is no launch-time console to restore. */
    if (machine && gs_reset_preserving_memory(machine) == GS_OK) {
        frame_failure_logged = false;
        audio_short_logged = false;
    }
#endif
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
        /* Start is Option, passed on at once. Start with Select is the
           frontend's quit chord, which the guest does not see while held. */
        bool start = input_state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START);
        bool select = input_state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT);
        if (start && !select)
            buttons |= GS_OPTION;
        /* A chord that includes Select never powers the console down. */
        if (session.power_id != NO_BUTTON && !(start && select) &&
            input_state(0, RETRO_DEVICE_JOYPAD, 0, session.power_id))
            buttons |= GS_POWER;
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
    flush_settled();
#endif
    if (video) {
        static uint32_t pixels[GS_WIDTH * GS_HEIGHT];
        for (size_t i = 0; i < sizeof(pixels) / sizeof(pixels[0]); ++i) {
            const uint8_t *rgb = frame.rgb24 + 3 * i;
            pixels[i] = (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2];
        }
        video(pixels, GS_WIDTH, GS_HEIGHT, GS_WIDTH * sizeof(*pixels));
    }
    if (audio_batch) {
        size_t consumed = audio_batch(frame.stereo, frame.audio_frames);
        if (frame.audio_frames != 0 && consumed < frame.audio_frames)
            log_short_audio(consumed, frame.audio_frames);
        /* The unconsumed remainder is dropped and never re-delivered. */
    } else if (audio) {
        for (size_t i = 0; i < frame.audio_frames; ++i)
            audio(frame.stereo[2 * i], frame.stereo[2 * i + 1]);
    }
}

unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
/* Save states also give the frontend run-ahead, which removes a game's own
   frames of input delay. */
size_t retro_serialize_size(void) { return gs_state_bytes(machine); }
bool retro_serialize(void *data, size_t len)
{
#ifdef GS_RETRO_PERSISTENCE
    persistence.states = true;
#endif
    return gs_state_save(machine, data, len) == GS_OK;
}
bool retro_unserialize(const void *data, size_t len)
{
#ifdef GS_RETRO_PERSISTENCE
    if (!machine || !prepare_load())
        return false;
#endif
    return gs_state_load(machine, data, len) == GS_OK;
}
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
void *retro_get_memory_data(unsigned id)
{
    if (id != RETRO_MEMORY_SYSTEM_RAM)
        return NULL;
    return gs_machine_ram(machine, NULL);
}
size_t retro_get_memory_size(unsigned id)
{
    if (id != RETRO_MEMORY_SYSTEM_RAM)
        return 0;
    size_t bytes = 0;
    (void)gs_machine_ram(machine, &bytes);
    return bytes;
}
