#define _POSIX_C_SOURCE 200809L
#include <libretro.h>
#include "geosatchel.h"
#include "read-cart.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

#define LOAD(fn, name) do { \
    void *sym = dlsym(handle, (name)); \
    if (!sym) { fprintf(stderr, "dlsym %s: %s\n", (name), dlerror()); exit(1); } \
    memcpy(&(fn), &sym, sizeof(fn)); \
} while (0)

static unsigned (*api_version)(void);
static void (*set_environment)(retro_environment_t);
static void (*set_video_refresh)(retro_video_refresh_t);
static void (*set_audio_sample)(retro_audio_sample_t);
static void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
static void (*set_input_poll)(retro_input_poll_t);
static void (*set_input_state)(retro_input_state_t);
static void (*init)(void);
static void (*deinit)(void);
static void (*get_system_info)(struct retro_system_info *);
static bool (*load_game)(const struct retro_game_info *);
static void (*unload_game)(void);
static void (*run)(void);

static const char *package_directory;
static const struct retro_variable *reported;
static bool nonblank;

static const struct {
    const char *key;
    const char *value;
} expected_options[] = {
    {"geosatchel_console_memory", "Remember console settings; enabled|disabled"},
    {"geosatchel_auto_power", "Power on at launch; enabled|disabled"},
    {"geosatchel_clock", "Console clock at launch; host|fixed"},
    {"geosatchel_language", "Console language; firmware|english|japanese"},
    {"geosatchel_power_button", "Pocket Power button; r3|l3|r2|l2|r|l|select|disabled"},
};

static void log_message(enum retro_log_level level, const char *format, ...)
{
    (void)level;
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
}

static const char *variable(const char *key)
{
    if (!strcmp(key, "geosatchel_clock"))
        return "fixed";
    if (!strcmp(key, "geosatchel_console_memory"))
        return "disabled";
    if (!strcmp(key, "geosatchel_auto_power"))
        return "disabled";
    return NULL;
}

static bool environment(unsigned command, void *data)
{
    switch (command) {
    case RETRO_ENVIRONMENT_SET_VARIABLES:
        reported = data;
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *request = data;
        request->value = variable(request->key);
        return request->value != NULL;
    }
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)data = package_directory;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        /* Read-only check: an absent directory is a success for gs_save_open. */
        return false;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        return *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = log_message;
        return true;
    default:
        return false;
    }
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
    if (!data)
        return;
    const uint8_t *frame = data;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            uint32_t color;
            memcpy(&color, frame + (size_t)y * pitch + x * sizeof(color), sizeof(color));
            if (color & UINT32_C(0x00ffffff)) {
                nonblank = true;
                return;
            }
        }
    }
}

static void audio(int16_t left, int16_t right)
{
    (void)left;
    (void)right;
}

static size_t audio_batch(const int16_t *data, size_t frames)
{
    (void)data;
    return frames;
}

static void input_poll(void)
{
}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
    (void)port;
    (void)device;
    (void)index;
    (void)id;
    return 0;
}

static bool join_path(char *out, size_t cap, const char *directory, const char *name)
{
    int length = snprintf(out, cap, "%s%s", directory, name);
    return length >= 0 && (size_t)length < cap;
}

/* Bounded "key = \"value\"" reader. Rejects overlong lines and values larger
   than the destination instead of truncating them. */
static bool info_value(const char *path, const char *key, char *out, size_t cap)
{
    FILE *file = fopen(path, "r");
    if (!file)
        return false;
    char line[512];
    bool found = false;
    size_t key_length = strlen(key);
    while (fgets(line, sizeof line, file)) {
        size_t length = strlen(line);
        if (length == sizeof line - 1 && line[length - 1] != '\n' && !feof(file)) {
            fclose(file);
            return false;
        }
        while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r'))
            line[--length] = '\0';
        char *cursor = line;
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        if (*cursor == '\0' || *cursor == '#')
            continue;
        if (strncmp(cursor, key, key_length) != 0)
            continue;
        cursor += key_length;
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        if (*cursor != '=')
            continue;
        ++cursor;
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        size_t value_length;
        if (*cursor == '"') {
            ++cursor;
            char *end = strchr(cursor, '"');
            if (!end)
                continue;
            value_length = (size_t)(end - cursor);
        } else {
            /* RetroArch also accepts unquoted values (firmware_count = 1). */
            char *end = cursor;
            while (*end && *end != ' ' && *end != '\t')
                ++end;
            value_length = (size_t)(end - cursor);
        }
        if (value_length >= cap) {
            fclose(file);
            return false;
        }
        memcpy(out, cursor, value_length);
        out[value_length] = '\0';
        found = true;
        break;
    }
    fclose(file);
    return found;
}

/* True when any line's first non-space characters begin with the core option
   prefix; the five options belong only in the core's SET_VARIABLES array. */
static bool info_has_prefix(const char *path, const char *prefix)
{
    FILE *file = fopen(path, "r");
    if (!file)
        return true;
    char line[512];
    bool found = false;
    size_t prefix_length = strlen(prefix);
    while (fgets(line, sizeof line, file)) {
        size_t length = strlen(line);
        if (length == sizeof line - 1 && line[length - 1] != '\n' && !feof(file)) {
            found = true;
            break;
        }
        char *cursor = line;
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        if (strncmp(cursor, prefix, prefix_length) == 0) {
            found = true;
            break;
        }
    }
    fclose(file);
    return found;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    package_directory = argv[1];

    char core_path[4096];
    CHECK(join_path(core_path, sizeof core_path, package_directory, "/geosatchel_libretro.so"));
    if (access(core_path, R_OK) != 0) {
        char fallback[4096];
        CHECK(join_path(fallback, sizeof fallback, package_directory, "/geosatchel_libretro.dylib"));
        if (access(fallback, R_OK) == 0) {
            memcpy(core_path, fallback, sizeof core_path);
        } else {
            fprintf(stderr, "missing core: %s\n", core_path);
            return 1;
        }
    }

    void *handle = dlopen(core_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        fprintf(stderr, "dlopen %s: %s\n", core_path, dlerror());
        return 1;
    }

    LOAD(api_version, "retro_api_version");
    LOAD(set_environment, "retro_set_environment");
    LOAD(set_video_refresh, "retro_set_video_refresh");
    LOAD(set_audio_sample, "retro_set_audio_sample");
    LOAD(set_audio_sample_batch, "retro_set_audio_sample_batch");
    LOAD(set_input_poll, "retro_set_input_poll");
    LOAD(set_input_state, "retro_set_input_state");
    LOAD(init, "retro_init");
    LOAD(deinit, "retro_deinit");
    LOAD(get_system_info, "retro_get_system_info");
    LOAD(load_game, "retro_load_game");
    LOAD(unload_game, "retro_unload_game");
    LOAD(run, "retro_run");

    unsigned version = api_version();
    if (version != RETRO_API_VERSION) {
        fprintf(stderr, "core API version %u, expected %u\n", version, (unsigned)RETRO_API_VERSION);
        return 1;
    }

    /* Install every callback before any other entry point: the core emits video
       only when a video callback is set. */
    set_environment(environment);
    set_video_refresh(video);
    set_audio_sample(audio);
    set_audio_sample_batch(audio_batch);
    set_input_poll(input_poll);
    set_input_state(input_state);

    char info_path[4096];
    CHECK(join_path(info_path, sizeof info_path, package_directory, "/geosatchel_libretro.info"));
    char value[256];
    CHECK(info_value(info_path, "display_name", value, sizeof value));
    CHECK(strcmp(value, "geosatchel") == 0);
    CHECK(info_value(info_path, "corename", value, sizeof value));
    CHECK(strcmp(value, "geosatchel") == 0);
    CHECK(info_value(info_path, "supported_extensions", value, sizeof value));
    CHECK(strcmp(value, "ngc|ngp") == 0);
    CHECK(info_value(info_path, "display_version", value, sizeof value));
    CHECK(strcmp(value, GS_EXPECTED_VERSION) == 0);
    CHECK(info_value(info_path, "core_options", value, sizeof value));
    CHECK(strcmp(value, "true") == 0);
    CHECK(info_value(info_path, "firmware_count", value, sizeof value));
    CHECK(strcmp(value, "1") == 0);
    CHECK(info_value(info_path, "firmware0_path", value, sizeof value));
    CHECK(strcmp(value, GS_FIRMWARE_NAME) == 0);
    CHECK(info_value(info_path, "firmware0_opt", value, sizeof value));
    CHECK(strcmp(value, "false") == 0);
    CHECK(!info_has_prefix(info_path, "geosatchel_"));

    init();
    struct retro_system_info system;
    get_system_info(&system);
    CHECK(info_value(info_path, "corename", value, sizeof value));
    CHECK(strcmp(value, system.library_name) == 0);
    CHECK(info_value(info_path, "supported_extensions", value, sizeof value));
    CHECK(strcmp(value, system.valid_extensions) == 0);
    CHECK(info_value(info_path, "display_version", value, sizeof value));
    CHECK(strcmp(value, system.library_version) == 0);

    CHECK(reported != NULL);
    for (size_t i = 0; i < sizeof(expected_options) / sizeof(expected_options[0]); ++i) {
        CHECK(reported[i].key && reported[i].value);
        CHECK(strcmp(reported[i].key, expected_options[i].key) == 0);
        CHECK(strcmp(reported[i].value, expected_options[i].value) == 0);
    }
    CHECK(reported[sizeof(expected_options) / sizeof(expected_options[0])].key == NULL);

    char cart_path[4096];
    CHECK(join_path(cart_path, sizeof cart_path, package_directory, "/boot-witness.ngc"));
    size_t size = 0;
    unsigned char *cart = read_cart(cart_path, GS_CART_MAX_BYTES + 1, &size);
    CHECK(cart != NULL);
    struct retro_game_info game = {.data = cart, .size = size};
    CHECK(load_game(&game));
    free(cart);
    for (int frame = 0; frame < 3; ++frame)
        run();
    CHECK(nonblank);
    unload_game();
    deinit();
    dlclose(handle);

    printf("package check: geosatchel loaded\n");
    return 0;
}
