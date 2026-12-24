#ifdef GS_PROBE_RESPONSE
/* mkdtemp is POSIX.1-2008; Darwin only exposes it at the full C level, so ask
   for Darwin extensions there and POSIX elsewhere. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#else
#define _POSIX_C_SOURCE 200809L
#endif
#endif
#include <libretro.h>
#include "geosatchel.h"
#include "read-cart.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef GS_PROBE_RESPONSE
#include "sha256.h"
#include <dirent.h>
#include <dlfcn.h>
#include <unistd.h>
#endif

enum { DEFAULT_CALLS = 180, MAX_CALLS = 36000, WINDOW = 40, MAX_AHEADS = 8, MAX_BUTTONS = 16 };

/* Every libretro entry point goes through this table. It is filled from the
   linked symbols by default and, when --core names a published archive, from
   that archive's exports, so the response mode and the positional path work
   against either core. */
struct retro_api {
    unsigned (*api_version)(void);
    void (*set_environment)(retro_environment_t);
    void (*set_video_refresh)(retro_video_refresh_t);
    void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*set_input_state)(retro_input_state_t);
    void (*init)(void);
    void (*deinit)(void);
    bool (*load_game)(const struct retro_game_info *);
    void (*unload_game)(void);
    void (*run)(void);
    size_t (*serialize_size)(void);
    bool (*serialize)(void *, size_t);
    bool (*unserialize)(const void *, size_t);
};
static struct retro_api api;
#ifdef GS_PROBE_RESPONSE
static void *core_handle;
#endif

static void api_linked(void)
{
    api.api_version = retro_api_version;
    api.set_environment = retro_set_environment;
    api.set_video_refresh = retro_set_video_refresh;
    api.set_audio_sample_batch = retro_set_audio_sample_batch;
    api.set_input_state = retro_set_input_state;
    api.init = retro_init;
    api.deinit = retro_deinit;
    api.load_game = retro_load_game;
    api.unload_game = retro_unload_game;
    api.run = retro_run;
    api.serialize_size = retro_serialize_size;
    api.serialize = retro_serialize;
    api.unserialize = retro_unserialize;
}

#ifdef GS_PROBE_RESPONSE
/* Loads a caller-named core archive and fills the table from its exports. Every
   symbol is required; a missing one closes the handle and names it. */
static bool api_core(const char *path)
{
    core_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!core_handle) {
        fprintf(stderr, "--core %s: %s\n", path, dlerror());
        return false;
    }
#define LOAD(field, name) do { \
    void *symbol = dlsym(core_handle, (name)); \
    if (!symbol) { \
        fprintf(stderr, "--core %s: missing %s: %s\n", path, (name), dlerror()); \
        dlclose(core_handle); \
        core_handle = NULL; \
        return false; \
    } \
    memcpy(&api.field, &symbol, sizeof(api.field)); \
} while (0)
    LOAD(api_version, "retro_api_version");
    LOAD(set_environment, "retro_set_environment");
    LOAD(set_video_refresh, "retro_set_video_refresh");
    LOAD(set_audio_sample_batch, "retro_set_audio_sample_batch");
    LOAD(set_input_state, "retro_set_input_state");
    LOAD(init, "retro_init");
    LOAD(deinit, "retro_deinit");
    LOAD(load_game, "retro_load_game");
    LOAD(unload_game, "retro_unload_game");
    LOAD(run, "retro_run");
    LOAD(serialize_size, "retro_serialize_size");
    LOAD(serialize, "retro_serialize");
    LOAD(unserialize, "retro_unserialize");
#undef LOAD
    unsigned version = api.api_version();
    if (version != RETRO_API_VERSION) {
        fprintf(stderr, "--core %s: API version %u, expected %u\n",
                path, version, (unsigned)RETRO_API_VERSION);
        dlclose(core_handle);
        core_handle = NULL;
        return false;
    }
    return true;
}
#endif
static const struct {
    const char *name;
    unsigned id;
} buttons[] = {
    {"a", RETRO_DEVICE_ID_JOYPAD_A}, {"b", RETRO_DEVICE_ID_JOYPAD_B},
    {"up", RETRO_DEVICE_ID_JOYPAD_UP}, {"down", RETRO_DEVICE_ID_JOYPAD_DOWN},
    {"left", RETRO_DEVICE_ID_JOYPAD_LEFT}, {"right", RETRO_DEVICE_ID_JOYPAD_RIGHT},
    {"option", RETRO_DEVICE_ID_JOYPAD_START}, {"power", RETRO_DEVICE_ID_JOYPAD_R3},
    {"select", RETRO_DEVICE_ID_JOYPAD_SELECT}
};
static uint16_t input_frames[MAX_CALLS + 1];
static FILE *audio_file;
static const char *system_directory, *save_directory, *capture_directory;
static unsigned null_video, nonblank_video, audio_callbacks, nonzero_audio;
static unsigned case_number, frame_number, run_calls;
static unsigned option_first, option_last, power_at, capture_every;
static bool captured;
static bool response_mode;

#ifdef GS_PROBE_RESPONSE
/* Response mode answers a held button with a per-frame picture digest, so a
   fixture whose idle picture is black still measures as a change. A branch is
   one fresh load: idle frames, then the press, then a WINDOW-frame comparison. */
static uint16_t cached_input;
static uint8_t *digest_target;
static const char *staged_firmware_path;
static char *staged_firmware_dir;
static uint8_t staged_digest[32];
/* Response mode points the adapter at this private copy of the save directory
   so the caller's directory is never written. */
static char *scratch_save_dir;
/* The adapter's refusal, captured from its log, and the pre-launch mismatch
   between a console file's embedded firmware digest and the staged firmware.
   The pre-launch precheck classifies the file the same way gs_console_load
   does; the log is only a fallback when the file cannot be read. */
static const char *adapter_refusal;     /* "foreign" or "damaged" */
static const char *precheck_refusal;    /* classification of the console file */
static bool console_file_present;
static bool firmware_mismatch;

struct response_options {
    const char *core;
    const char *firmware;
    unsigned start, offsets, hold;
    unsigned ahead[MAX_AHEADS];
    unsigned ahead_count;
    unsigned buttons[MAX_BUTTONS];
    unsigned button_count;
    bool require_measured;
};
#endif

static void log_message(enum retro_log_level level, const char *format, ...)
{
    if (level < RETRO_LOG_WARN)
        return;
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    fputs(line, stdout);
#ifdef GS_PROBE_RESPONSE
    /* The precheck names the refusal from the file itself; the adapter's log is
       only consulted when the file could not be read, because its load-time
       messages cannot tell a foreign console from a damaged one. */
    if (!precheck_refusal) {
        if (strstr(line, "starting from setup"))
            adapter_refusal = "foreign";
        else if (strstr(line, "saved console refused"))
            adapter_refusal = "damaged";
    }
#endif
}

/* GS_PROBE_VARIABLES overrides these. Runs stay deterministic by default: a
   fixed clock, no remembered console, and no automatic power-on when the run
   presses Power itself. */
static const char *variables;
static const char *variable(const char *key)
{
    static char value[32];
    size_t length = strlen(key);
    for (const char *s = variables; s && *s;) {
        size_t item = strcspn(s, ",");
        if (item > length && item - length - 1 < sizeof(value) && s[length] == '=' &&
            !strncmp(s, key, length)) {
            memcpy(value, s + length + 1, item - length - 1);
            value[item - length - 1] = '\0';
            return value;
        }
        s += item + (s[item] == ',');
    }
    if (!strcmp(key, "geosatchel_clock"))
        return "fixed";
    if (!strcmp(key, "geosatchel_console_memory")) {
#ifdef GS_PROBE_RESPONSE
        /* --firmware turns console memory on only when a console file exists,
           so a mismatch is refused at runtime while a fresh authored-fixture
           run keeps the deterministic disabled default. GS_PROBE_VARIABLES
           still wins because it is read above. */
        if (staged_firmware_path && console_file_present)
            return "enabled";
#endif
        return "disabled";
    }
    if (!strcmp(key, "geosatchel_auto_power") && getenv("GS_PROBE_POWER_AT"))
        return "disabled";
    return NULL;
}

static bool environment(unsigned command, void *data)
{
    switch (command) {
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *request = data;
        request->value = variable(request->key);
        return request->value != NULL;
    }
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)data = system_directory;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)data = save_directory;
        return save_directory && save_directory[0];
#ifdef GS_PROBE_RESPONSE
    case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
        /* Response mode serializes between frames; the normal context keeps the
           adapter's save-state path, not the run-ahead secondary one. */
        *(int *)data = RETRO_SAVESTATE_CONTEXT_NORMAL;
        return true;
#endif
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        return *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = log_message;
        return true;
    default:
        return false;
    }
}

static bool capture(const uint8_t *frame, unsigned width, unsigned height, size_t pitch)
{
    char path[4096];
    int len = snprintf(path, sizeof(path), "%s/case-%u-frame-%u.ppm",
                       capture_directory, case_number, frame_number);
    if (len < 0 || (size_t)len >= sizeof(path))
        return false;
    FILE *out = fopen(path, "wbx");
    if (!out)
        return false;
    bool ok = fprintf(out, "P6\n%u %u\n255\n", width, height) > 0;
    for (unsigned y = 0; ok && y < height; ++y) {
        for (unsigned x = 0; ok && x < width; ++x) {
            uint32_t color;
            memcpy(&color, frame + (size_t)y * pitch + x * sizeof(color), sizeof(color));
            const uint8_t rgb[] = {(uint8_t)(color >> 16), (uint8_t)(color >> 8), (uint8_t)color};
            ok = fwrite(rgb, 1, sizeof(rgb), out) == sizeof(rgb);
        }
    }
    if (fclose(out) || !ok) {
        remove(path);
        return false;
    }
    return true;
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
    if (!data) {
        ++null_video;
#ifdef GS_PROBE_RESPONSE
        if (response_mode && digest_target)
            memset(digest_target, 0, 32);
#endif
        return;
    }
#ifdef GS_PROBE_RESPONSE
    if (response_mode && digest_target)
        lf_sha256_bytes(data, (size_t)height * pitch, digest_target);
#endif
    const uint8_t *frame = data;
    if (!response_mode && capture_directory && frame_number == run_calls)
        captured = capture(frame, width, height, pitch);
    else if (!response_mode && capture_directory && capture_every &&
             frame_number % capture_every == 0 &&
             !capture(frame, width, height, pitch))
        capture_every = 0; /* Report once, through the missing final frame. */
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            uint32_t color;
            memcpy(&color, frame + (size_t)y * pitch + x * sizeof(color), sizeof(color));
            if (color & UINT32_C(0x00ffffff)) {
                ++nonblank_video;
                return;
            }
        }
    }
}

static size_t audio(const int16_t *data, size_t frames)
{
    ++audio_callbacks;
    if (audio_file && fwrite(data, 2 * sizeof(*data), frames, audio_file) != frames) {
        fclose(audio_file);
        audio_file = NULL;
        puts("audio capture could not be written");
    }
    for (size_t i = 0; i < frames * 2; ++i) {
        if (data[i] != 0) {
            ++nonzero_audio;
            break;
        }
    }
    return frames;
}

static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    if (port != 0 || device != RETRO_DEVICE_JOYPAD || index != 0)
        return 0;
#ifdef GS_PROBE_RESPONSE
    if (response_mode)
        return id < 16 && (cached_input & (1u << id)) != 0;
#endif
    if (id == RETRO_DEVICE_ID_JOYPAD_R3 && frame_number == power_at)
        return 1;
    if (id == RETRO_DEVICE_ID_JOYPAD_START &&
        frame_number >= option_first && frame_number <= option_last)
        return 1;
    return id < 16 && (input_frames[frame_number] & (1u << id)) != 0;
}

static bool parse_input(const char *script)
{
    for (;;) {
        char *separator, *end;
        errno = 0;
        unsigned long first = strtoul(script, &separator, 10);
        if (errno || separator == script || *separator != ':' || !first || first > run_calls)
            return false;
        const char *last_arg = separator + 1;
        unsigned long last = strtoul(last_arg, &end, 10);
        if (errno || end == last_arg || *end != ':' || last < first || last > run_calls)
            return false;
        const char *name = end + 1;
        size_t length = strcspn(name, ",");
        unsigned i = 0;
        while (i < sizeof(buttons) / sizeof(buttons[0]) &&
               (strlen(buttons[i].name) != length || strncmp(name, buttons[i].name, length)))
            ++i;
        if (i == sizeof(buttons) / sizeof(buttons[0]))
            return false;
        for (unsigned long frame = first; frame <= last; ++frame)
            input_frames[frame] |= (uint16_t)(1u << buttons[i].id);
        if (!name[length])
            return true;
        script = name + length + 1;
    }
}

#ifdef GS_PROBE_RESPONSE
/* Bounded count parsing, the same strtoul/errno style as the GS_PROBE_* values. */
static bool parse_count(const char *flag, const char *text, unsigned long min,
                        unsigned long max, unsigned *out)
{
    char *end;
    errno = 0;
    unsigned long value = strtoul(text, &end, 10);
    if (errno || end == text || *end || value < min || value > max) {
        fprintf(stderr, "%s must be between %lu and %lu.\n", flag, min, max);
        return false;
    }
    *out = (unsigned)value;
    return true;
}

static bool parse_buttons(const char *text, struct response_options *options)
{
    options->button_count = 0;
    for (;;) {
        size_t length = strcspn(text, ",");
        if (!length) {
            fputs("--buttons needs comma-separated names like a,b.\n", stderr);
            return false;
        }
        unsigned i = 0;
        while (i < sizeof(buttons) / sizeof(buttons[0]) &&
               (strlen(buttons[i].name) != length || strncmp(text, buttons[i].name, length)))
            ++i;
        if (i == sizeof(buttons) / sizeof(buttons[0])) {
            fprintf(stderr, "--buttons: unknown button %.*s.\n", (int)length, text);
            return false;
        }
        if (options->button_count == MAX_BUTTONS) {
            fprintf(stderr, "--buttons takes at most %d names.\n", MAX_BUTTONS);
            return false;
        }
        options->buttons[options->button_count++] = i;
        if (!text[length])
            return true;
        text += length + 1;
    }
}

static bool parse_aheads(const char *text, struct response_options *options)
{
    options->ahead_count = 0;
    for (;;) {
        size_t length = strcspn(text, ",");
        char item[16];
        if (!length || length >= sizeof(item)) {
            fputs("--ahead needs comma-separated frame counts like 0,2.\n", stderr);
            return false;
        }
        memcpy(item, text, length);
        item[length] = '\0';
        if (options->ahead_count == MAX_AHEADS) {
            fprintf(stderr, "--ahead takes at most %d values.\n", MAX_AHEADS);
            return false;
        }
        if (!parse_count("--ahead", item, 0, MAX_CALLS,
                         &options->ahead[options->ahead_count]))
            return false;
        ++options->ahead_count;
        if (!text[length])
            return true;
        text += length + 1;
    }
}

/* Parses the leading --flag value pairs and returns the index of the first
   positional argument, or -1 when an option is malformed. */
static int parse_response_flags(int argc, char **argv, struct response_options *options)
{
    *options = (struct response_options){.start = 40, .offsets = 1, .hold = 12};
    options->ahead[0] = 0;
    options->ahead_count = 1;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] == '-') {
        const char *flag = argv[i];
        if (!strcmp(flag, "--require-measured")) {
            options->require_measured = true;
            ++i;
            continue;
        }
        if (i + 1 >= argc) {
            fprintf(stderr, "%s needs a value.\n", flag);
            return -1;
        }
        const char *value = argv[i + 1];
        if (!strcmp(flag, "--core")) {
            options->core = value;
        } else if (!strcmp(flag, "--firmware")) {
            options->firmware = value;
        } else if (!strcmp(flag, "--buttons")) {
            if (!parse_buttons(value, options))
                return -1;
        } else if (!strcmp(flag, "--start")) {
            if (!parse_count(flag, value, 0, MAX_CALLS, &options->start))
                return -1;
        } else if (!strcmp(flag, "--offsets")) {
            if (!parse_count(flag, value, 1, MAX_CALLS, &options->offsets))
                return -1;
        } else if (!strcmp(flag, "--hold")) {
            if (!parse_count(flag, value, 1, MAX_CALLS, &options->hold))
                return -1;
        } else if (!strcmp(flag, "--ahead")) {
            if (!parse_aheads(value, options))
                return -1;
        } else {
            fprintf(stderr, "Unknown option %s.\n", flag);
            return -1;
        }
        i += 2;
    }
    return i;
}

/* Copies the firmware into a private system directory as geosatchel-boot.bios,
   so the caller's tree is never written and the run uses exactly that BIOS. */
static bool stage_firmware(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "--firmware %s could not be read.\n", path);
        return false;
    }
    unsigned char *bytes = malloc(GS_FIRMWARE_BYTES + 1);
    if (!bytes) {
        fclose(file);
        return false;
    }
    size_t size = fread(bytes, 1, GS_FIRMWARE_BYTES + 1, file);
    int failed = ferror(file);
    fclose(file);
    if (failed || size != GS_FIRMWARE_BYTES) {
        fprintf(stderr, "--firmware must name a %d-byte BIOS.\n", GS_FIRMWARE_BYTES);
        free(bytes);
        return false;
    }
    const char *root = getenv("TMPDIR");
    char template[4096];
    int length = snprintf(template, sizeof(template), "%s/geosatchel-probe-XXXXXX",
                          root && root[0] ? root : "/tmp");
    if (length < 0 || (size_t)length >= sizeof(template) || !mkdtemp(template)) {
        fputs("--firmware staging directory could not be created.\n", stderr);
        free(bytes);
        return false;
    }
    char target[4096];
    length = snprintf(target, sizeof(target), "%s/" GS_FIRMWARE_NAME, template);
    if (length < 0 || (size_t)length >= sizeof(target)) {
        rmdir(template);
        free(bytes);
        return false;
    }
    bool written = false;
    FILE *out = fopen(target, "wbx");
    if (out) {
        written = fwrite(bytes, 1, size, out) == size;
        if (fclose(out))
            written = false;
    }
    if (!written || !lf_sha256_bytes(bytes, size, staged_digest)) {
        remove(target);
        rmdir(template);
        free(bytes);
        fputs("--firmware could not be staged.\n", stderr);
        return false;
    }
    free(bytes);
    staged_firmware_path = strdup(target);
    staged_firmware_dir = strdup(template);
    if (!staged_firmware_path || !staged_firmware_dir) {
        if (staged_firmware_path)
            remove(staged_firmware_path);
        rmdir(template);
        free((void *)staged_firmware_path);
        free(staged_firmware_dir);
        staged_firmware_path = NULL;
        staged_firmware_dir = NULL;
        return false;
    }
    return true;
}

static void cleanup_firmware(void)
{
    if (staged_firmware_path) {
        remove(staged_firmware_path);
        free((void *)staged_firmware_path);
        staged_firmware_path = NULL;
    }
    if (staged_firmware_dir) {
        rmdir(staged_firmware_dir);
        free(staged_firmware_dir);
        staged_firmware_dir = NULL;
    }
}

/* Removes every file the adapter wrote into the private save directory, then
   the directory itself. Safe to call on any exit path. */
static void cleanup_save_directory(void)
{
    if (!scratch_save_dir)
        return;
    DIR *directory = opendir(scratch_save_dir);
    if (directory) {
        struct dirent *entry;
        while ((entry = readdir(directory))) {
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            char path[4096];
            int length = snprintf(path, sizeof(path), "%s/%s", scratch_save_dir, entry->d_name);
            if (length > 0 && (size_t)length < sizeof(path))
                remove(path);
        }
        closedir(directory);
    }
    rmdir(scratch_save_dir);
    free(scratch_save_dir);
    scratch_save_dir = NULL;
}

/* Response mode must not write the caller's save directory: the adapter
   rewrites the console file on every unload and backs up a damaged one first.
   Copy any existing console file into a private temp directory and point the
   adapter there. The copy is what the precheck and the run both see. */
static bool stage_save_directory(void)
{
    if (!response_mode)
        return true;
    const char *root = getenv("TMPDIR");
    char template[4096];
    int length = snprintf(template, sizeof(template), "%s/geosatchel-probe-save-XXXXXX",
                          root && root[0] ? root : "/tmp");
    if (length < 0 || (size_t)length >= sizeof(template) || !mkdtemp(template)) {
        fputs("response mode could not create a save directory.\n", stderr);
        return false;
    }
    scratch_save_dir = strdup(template);
    if (!scratch_save_dir) {
        rmdir(template);
        return false;
    }
    if (save_directory && save_directory[0]) {
        char source[4096], target[4096];
        int from = snprintf(source, sizeof(source), "%s/geosatchel-console.gsc", save_directory);
        int to = snprintf(target, sizeof(target), "%s/geosatchel-console.gsc", scratch_save_dir);
        if (from < 0 || (size_t)from >= sizeof(source) ||
            to < 0 || (size_t)to >= sizeof(target)) {
            cleanup_save_directory();
            fputs("response mode save path is too long.\n", stderr);
            return false;
        }
        FILE *in = fopen(source, "rb");
        if (in) {
            FILE *out = fopen(target, "wbx");
            bool copied = out != NULL;
            if (out) {
                uint8_t buffer[4096];
                size_t bytes;
                while (copied && (bytes = fread(buffer, 1, sizeof(buffer), in)) > 0)
                    copied = fwrite(buffer, 1, bytes, out) == bytes;
                if (ferror(in))
                    copied = false;
                if (fclose(out))
                    copied = false;
            }
            if (fclose(in))
                copied = false;
            if (!copied) {
                cleanup_save_directory();
                fputs("response mode could not copy the console file.\n", stderr);
                return false;
            }
        }
    }
    save_directory = scratch_save_dir;
    return true;
}

/* The console file is an 8-byte signature, the 32-byte firmware digest, the
   32-byte state digest and the state itself (adapters/libretro/save.c).
   Classify it in the same order as gs_console_load: the size and signature
   identify the file, the firmware digest says whose it is, and the state digest
   proves the payload. A size, signature or state-digest failure is damage; a
   signature-valid file written by other firmware is foreign. */
static void precheck_console(void)
{
    enum { SIGNATURE_BYTES = 8, DIGEST_BYTES = 32, HEADER_BYTES = SIGNATURE_BYTES + 2 * DIGEST_BYTES };
    static const uint8_t signature[SIGNATURE_BYTES] = {'G', 'S', 'C', 'F', 1};
    console_file_present = false;
    firmware_mismatch = false;
    precheck_refusal = NULL;
    if (!staged_firmware_path || !save_directory || !save_directory[0])
        return;
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/geosatchel-console.gsc", save_directory);
    if (length < 0 || (size_t)length >= sizeof(path))
        return;
    FILE *file = fopen(path, "rb");
    if (!file)
        return;
    console_file_present = true;
    size_t expected = (size_t)HEADER_BYTES + GS_CONSOLE_BYTES;
    uint8_t *bytes = malloc(expected + 1);
    if (!bytes) {
        fclose(file);
        return;
    }
    size_t size = fread(bytes, 1, expected + 1, file);
    bool failed = ferror(file);
    fclose(file);
    if (failed || size != expected) {
        precheck_refusal = "damaged";
    } else if (memcmp(bytes, signature, sizeof(signature)) != 0) {
        precheck_refusal = "damaged";
    } else if (memcmp(bytes + SIGNATURE_BYTES, staged_digest, DIGEST_BYTES) != 0) {
        firmware_mismatch = true;
        precheck_refusal = "foreign";
    } else {
        uint8_t digest[DIGEST_BYTES];
        if (!lf_sha256_bytes(bytes + HEADER_BYTES, GS_CONSOLE_BYTES, digest) ||
            memcmp(bytes + SIGNATURE_BYTES + DIGEST_BYTES, digest, DIGEST_BYTES) != 0)
            precheck_refusal = "damaged";
    }
    free(bytes);
}

/* Fixed cause enum with the plan's precedence: a named mismatch, then the
   adapter's refusal, then why --require-measured could not prove a response. */
static const char *case_cause(bool measured, const struct response_options *options)
{
    if (firmware_mismatch)
        return "firmware-mismatch";
    if (adapter_refusal)
        return strcmp(adapter_refusal, "foreign") == 0 ? "refused-foreign" : "refused-damaged";
    if (options->require_measured && !measured)
        return console_file_present ? "unmeasured" : "absent";
    return NULL;
}

static void report_unmeasured(const int *found, const struct response_options *options)
{
    unsigned b_n = options->button_count, o_n = options->offsets;
    bool pair = options->ahead_count >= 2;
    int spread = pair ? (int)options->ahead[1] - (int)options->ahead[0] : 0;
    for (unsigned b = 0; b < b_n; ++b) {
        bool any = false;
        for (unsigned o = 0; o < o_n; ++o) {
            int first = found[((size_t)0 * b_n + b) * o_n + o];
            if (first < 0)
                continue;
            any = true;
            if (!pair)
                continue;
            int second = found[((size_t)1 * b_n + b) * o_n + o];
            if (second < 0 || first - second != spread)
                fprintf(stderr, "probe-response: %s offset %u found%u=%d found%u=%d, "
                        "expected a %d-frame shift.\n", buttons[options->buttons[b]].name,
                        o, options->ahead[0], first, options->ahead[1], second, spread);
        }
        if (!any)
            fprintf(stderr, "probe-response: %s found%u=null, no response measured.\n",
                    buttons[options->buttons[b]].name, options->ahead[0]);
    }
}

/* One displayed frame with the run-ahead step from tests/libretro-runahead.c:
   run the real frame, save, run N speculative frames with the same input, and
   restore. The last speculative picture is the one the player sees, and its
   digest is what digest_target received. */
static bool response_step(unsigned ahead)
{
    api.run();
    if (!ahead)
        return true;
    size_t bytes = api.serialize_size();
    if (!bytes)
        return false;
    void *state = malloc(bytes);
    if (!state)
        return false;
    bool ok = api.serialize(state, bytes);
    for (unsigned i = 0; ok && i < ahead; ++i)
        api.run();
    ok = ok && api.unserialize(state, bytes);
    free(state);
    return ok;
}

/* A fresh load run for `span` frames. A zero mask is the idle reference. */
static bool run_branch(const unsigned char *cart, size_t size, unsigned ahead,
                       unsigned start, unsigned hold, unsigned mask, unsigned span,
                       uint8_t *digests)
{
    struct retro_game_info game = {.data = cart, .size = size};
    if (!api.load_game(&game))
        return false;
    for (unsigned frame = 0; frame < span; ++frame) {
        bool pressed = mask && frame >= start && frame < start + hold;
        cached_input = pressed ? (uint16_t)mask : 0;
        digest_target = digests + (size_t)frame * 32;
        if (!response_step(ahead)) {
            api.unload_game();
            return false;
        }
    }
    api.unload_game();
    return true;
}

static unsigned distinct_digests(const uint8_t *digests, unsigned count)
{
    unsigned distinct = 0;
    for (unsigned i = 0; i < count; ++i) {
        bool seen = false;
        for (unsigned j = 0; j < i && !seen; ++j)
            seen = memcmp(digests + (size_t)i * 32, digests + (size_t)j * 32, 32) == 0;
        if (!seen)
            ++distinct;
    }
    return distinct;
}

/* Every button responds at the first ahead value, and each response shifts by
   exactly the ahead spread at the second one. */
static bool measured_ok(const int *found, const struct response_options *options)
{
    unsigned b_n = options->button_count, o_n = options->offsets;
    bool pair = options->ahead_count >= 2;
    int spread = pair ? (int)options->ahead[1] - (int)options->ahead[0] : 0;
    for (unsigned b = 0; b < b_n; ++b) {
        bool any = false;
        for (unsigned o = 0; o < o_n; ++o) {
            int first = found[((size_t)0 * b_n + b) * o_n + o];
            if (first < 0)
                continue;
            any = true;
            if (pair) {
                int second = found[((size_t)1 * b_n + b) * o_n + o];
                if (second < 0 || first - second != spread)
                    return false;
            }
        }
        if (!any)
            return false;
    }
    return true;
}

static void print_found(const int *found, const struct response_options *options,
                        unsigned ahead_index, unsigned ahead)
{
    unsigned b_n = options->button_count, o_n = options->offsets;
    printf(",\"found%u\":{", ahead);
    for (unsigned b = 0; b < b_n; ++b) {
        if (b)
            putchar(',');
        printf("\"%s\":[", buttons[options->buttons[b]].name);
        for (unsigned o = 0; o < o_n; ++o) {
            int value = found[((size_t)ahead_index * b_n + b) * o_n + o];
            if (o)
                putchar(',');
            if (value < 0)
                fputs("null", stdout);
            else
                printf("%d", value);
        }
        putchar(']');
    }
    putchar('}');
}

static int response_case(const unsigned char *cart, size_t size,
                         const struct response_options *options)
{
    /* Never leave a pointer into a freed buffer live across calls: a video
       callback after this returns (a later load_game or deinit, reachable via
       --core) would write into the heap the buffers used to occupy. */
    digest_target = NULL;
    unsigned span = options->start + options->offsets + WINDOW;
    if (span > MAX_CALLS) {
        fprintf(stderr, "probe: response window %u exceeds %d calls.\n", span, MAX_CALLS);
        return 2;
    }
    unsigned b_n = options->button_count, o_n = options->offsets;
    uint8_t *idle = malloc((size_t)span * 32);
    uint8_t *got = malloc((size_t)span * 32);
    size_t found_count = (size_t)options->ahead_count * b_n * o_n;
    int *found = malloc(found_count * sizeof(*found));
    if (!idle || !got || !found) {
        fputs("probe: out of memory.\n", stderr);
        free(idle);
        free(got);
        free(found);
        return 2;
    }
    null_video = nonblank_video = audio_callbacks = nonzero_audio = 0;
    unsigned idle_distinct = 0;
    int result = 0;

    for (unsigned a = 0; a < options->ahead_count; ++a) {
        unsigned ahead = options->ahead[a];
        if (!run_branch(cart, size, ahead, options->start, 0, 0, span, idle)) {
            fputs("probe: idle branch failed.\n", stderr);
            result = 1;
            goto done;
        }
        if (a == 0)
            /* idle_distinct describes the idle reference a press is measured
               against: the WINDOW frames from start. It is independent of the
               offset count, and it excludes the boot frames before start, so a
               static setup screen reads 1 rather than the number of boot
               pictures. */
            idle_distinct = distinct_digests(idle + (size_t)options->start * 32, WINDOW);
        for (unsigned b = 0; b < b_n; ++b) {
            unsigned mask = 1u << buttons[options->buttons[b]].id;
            for (unsigned o = 0; o < o_n; ++o) {
                if (!run_branch(cart, size, ahead, options->start + o, options->hold,
                                mask, span, got)) {
                    fprintf(stderr, "probe: %s branch failed.\n",
                            buttons[options->buttons[b]].name);
                    result = 1;
                    goto done;
                }
                int first_change = -1;
                for (unsigned k = 0; k < WINDOW && options->start + o + k < span; ++k) {
                    unsigned index = options->start + o + k;
                    if (memcmp(got + (size_t)index * 32, idle + (size_t)index * 32, 32) != 0) {
                        first_change = (int)(k + 1);
                        break;
                    }
                }
                found[((size_t)a * b_n + b) * o_n + o] = first_change;
            }
        }
    }

    bool measured = measured_ok(found, options);
    const char *cause = case_cause(measured, options);
    printf("calls=%u null_video=%u nonblank_video=%u audio_callbacks=%u nonzero_audio_callbacks=%u\n",
           span, null_video, nonblank_video, audio_callbacks, nonzero_audio);
    printf("{\"cause\":");
    if (cause)
        printf("\"%s\"", cause);
    else
        fputs("null", stdout);
    printf(",\"adapter_refusal\":");
    if (adapter_refusal)
        printf("\"%s\"", adapter_refusal);
    else
        fputs("null", stdout);
    printf(",\"idle_distinct\":%u,\"measured\":%s", idle_distinct, measured ? "true" : "false");
    for (unsigned a = 0; a < options->ahead_count; ++a)
        print_found(found, options, a, options->ahead[a]);
    puts("}");
    if (options->require_measured && !measured) {
        report_unmeasured(found, options);
        result = 1;
    }

done:
    /* The buffers are about to be freed; suppress any callback that would
       write through the now-dangling target. */
    digest_target = NULL;
    free(idle);
    free(got);
    free(found);
    return result;
}
#endif

int main(int argc, char **argv)
{
    api_linked();
    int first = 1;
#ifdef GS_PROBE_RESPONSE
    struct response_options options = {0};
    first = parse_response_flags(argc, argv, &options);
    if (first < 0)
        return 2;
    if (options.core && !api_core(options.core))
        return 2;
#endif
    if (argc - first < 2) {
        fputs("Usage: gs-libretro-probe SYSTEM-DIRECTORY CART [CART ...]\n", stderr);
        return 2;
    }
    system_directory = argv[first];
    save_directory = getenv("GS_PROBE_SAVE_DIRECTORY");
    capture_directory = getenv("GS_PROBE_CAPTURE_DIRECTORY");
    variables = getenv("GS_PROBE_VARIABLES");
    if (capture_directory && !capture_directory[0]) {
        fputs("GS_PROBE_CAPTURE_DIRECTORY must name an existing directory.\n", stderr);
        return 2;
    }
    run_calls = DEFAULT_CALLS;
    const char *calls = getenv("GS_PROBE_CALLS");
    if (calls) {
        char *end;
        errno = 0;
        unsigned long count = strtoul(calls, &end, 10);
        if (errno || end == calls || *end || !count || count > MAX_CALLS) {
            fprintf(stderr, "GS_PROBE_CALLS must be between 1 and %d.\n", MAX_CALLS);
            return 2;
        }
        run_calls = (unsigned)count;
    }
    const char *every = getenv("GS_PROBE_CAPTURE_EVERY");
    if (every) {
        char *end;
        errno = 0;
        unsigned long count = strtoul(every, &end, 10);
        if (errno || end == every || *end || !count || count > MAX_CALLS) {
            fprintf(stderr, "GS_PROBE_CAPTURE_EVERY must be between 1 and %d.\n", MAX_CALLS);
            return 2;
        }
        capture_every = (unsigned)count;
    }
    const char *sound = getenv("GS_PROBE_AUDIO_FILE");
    if (sound) {
        audio_file = fopen(sound, "wbx");
        if (!audio_file) {
            fputs("GS_PROBE_AUDIO_FILE must name a new writable file.\n", stderr);
            return 2;
        }
    }
    const char *option = getenv("GS_PROBE_OPTION_RANGE");
    if (option) {
        char *separator, *end;
        errno = 0;
        unsigned long first_call = strtoul(option, &separator, 10);
        if (errno || separator == option || *separator != ':' || !first_call ||
            first_call > run_calls) {
            fputs("GS_PROBE_OPTION_RANGE must be FIRST:LAST within the run.\n", stderr);
            return 2;
        }
        const char *last_arg = separator + 1;
        unsigned long last = strtoul(last_arg, &end, 10);
        if (errno || end == last_arg || *end || last < first_call || last > run_calls) {
            fputs("GS_PROBE_OPTION_RANGE must be FIRST:LAST within the run.\n", stderr);
            return 2;
        }
        option_first = (unsigned)first_call;
        option_last = (unsigned)last;
        printf("option_first=%u option_last=%u\n", option_first, option_last);
    }
    const char *power = getenv("GS_PROBE_POWER_AT");
    if (power) {
        char *end;
        errno = 0;
        unsigned long call = strtoul(power, &end, 10);
        if (errno || end == power || *end || !call || call >= run_calls) {
            fputs("GS_PROBE_POWER_AT needs a call followed by a release within the run.\n", stderr);
            return 2;
        }
        power_at = (unsigned)call;
        printf("power_press=%u power_release=%u\n", power_at, power_at + 1);
    }
    const char *script = getenv("GS_PROBE_INPUT");
    if (script && !parse_input(script)) {
        fputs("GS_PROBE_INPUT needs comma-separated FIRST:LAST:BUTTON ranges within the run.\n", stderr);
        return 2;
    }
    if (script)
        printf("input=%s\n", script);
#ifdef GS_PROBE_RESPONSE
    response_mode = options.button_count > 0;
    if (options.firmware) {
        if (!stage_firmware(options.firmware))
            return 2;
        system_directory = staged_firmware_dir;
    }
    /* Response mode runs against a private save directory so the caller's is
       never written; stage it before the precheck reads the console file. */
    if (!stage_save_directory()) {
        cleanup_firmware();
        return 2;
    }
    precheck_console();
#endif
    if (option || power || script || response_mode)
        api.set_input_state(input);
    api.set_environment(environment);
    api.set_video_refresh(video);
    api.set_audio_sample_batch(audio);
    api.init();
    int result = 0;
    for (int i = first + 1; i < argc; ++i) {
        size_t size = 0;
        unsigned char *cart = read_cart(argv[i], GS_CART_MAX_BYTES + 1, &size);
        case_number = (unsigned)(i - first);
        printf("case=%u\n", case_number);
#ifdef GS_PROBE_RESPONSE
        /* Start each case from the precheck's classification; the log fallback
           in log_message may refine it only when the precheck could not read
           the file. */
        adapter_refusal = precheck_refusal;
#endif
        if (!cart) {
            puts("cartridge could not be read");
            result = 1;
            continue;
        }
#ifdef GS_PROBE_RESPONSE
        if (response_mode) {
            int status = response_case(cart, size, &options);
            free(cart);
            if (status)
                result = status;
            continue;
        }
#endif
        struct retro_game_info game = {.data = cart, .size = size};
        bool loaded = api.load_game(&game);
        free(cart);
        if (!loaded) {
            puts("load refused");
            result = 1;
            continue;
        }
        null_video = nonblank_video = audio_callbacks = nonzero_audio = 0;
        captured = false;
        for (frame_number = 1; frame_number <= run_calls; ++frame_number)
            api.run();
        printf("calls=%u null_video=%u nonblank_video=%u audio_callbacks=%u nonzero_audio_callbacks=%u\n",
               run_calls, null_video, nonblank_video, audio_callbacks, nonzero_audio);
        if (capture_directory && !captured) {
            puts("final frame could not be captured");
            result = 1;
        }
        api.unload_game();
    }
    api.deinit();
    if (audio_file && fclose(audio_file))
        result = 1;
#ifdef GS_PROBE_RESPONSE
    cleanup_save_directory();
    cleanup_firmware();
    if (core_handle)
        dlclose(core_handle);
#endif
    return result;
}
