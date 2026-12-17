#include <libretro.h>
#include "geosatchel.h"
#include "read-cart.h"

#include <errno.h>
#include <stdarg.h>
#include <string.h>

enum { DEFAULT_CALLS = 180, MAX_CALLS = 36000 };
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

static void log_message(enum retro_log_level level, const char *format, ...)
{
    if (level < RETRO_LOG_WARN)
        return;
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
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
    if (!strcmp(key, "geosatchel_console_memory"))
        return "disabled";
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
        return;
    }
    const uint8_t *frame = data;
    if (capture_directory && frame_number == run_calls)
        captured = capture(frame, width, height, pitch);
    else if (capture_directory && capture_every && frame_number % capture_every == 0 &&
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

int main(int argc, char **argv)
{
    if (argc < 3) {
        fputs("Usage: gs-libretro-probe SYSTEM-DIRECTORY CART [CART ...]\n", stderr);
        return 2;
    }
    system_directory = argv[1];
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
        unsigned long first = strtoul(option, &separator, 10);
        if (errno || separator == option || *separator != ':' || !first || first > run_calls) {
            fputs("GS_PROBE_OPTION_RANGE must be FIRST:LAST within the run.\n", stderr);
            return 2;
        }
        const char *last_arg = separator + 1;
        unsigned long last = strtoul(last_arg, &end, 10);
        if (errno || end == last_arg || *end || last < first || last > run_calls) {
            fputs("GS_PROBE_OPTION_RANGE must be FIRST:LAST within the run.\n", stderr);
            return 2;
        }
        option_first = (unsigned)first;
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
    if (option || power || script)
        retro_set_input_state(input);
    retro_set_environment(environment);
    retro_set_video_refresh(video);
    retro_set_audio_sample_batch(audio);
    retro_init();
    int result = 0;
    for (int i = 2; i < argc; ++i) {
        size_t size = 0;
        unsigned char *cart = read_cart(argv[i], GS_CART_MAX_BYTES + 1, &size);
        case_number = (unsigned)(i - 1);
        printf("case=%u\n", case_number);
        if (!cart) {
            puts("cartridge could not be read");
            result = 1;
            continue;
        }
        struct retro_game_info game = {.data = cart, .size = size};
        bool loaded = retro_load_game(&game);
        free(cart);
        if (!loaded) {
            puts("load refused");
            result = 1;
            continue;
        }
        null_video = nonblank_video = audio_callbacks = nonzero_audio = 0;
        captured = false;
        for (frame_number = 1; frame_number <= run_calls; ++frame_number)
            retro_run();
        printf("calls=%u null_video=%u nonblank_video=%u audio_callbacks=%u nonzero_audio_callbacks=%u\n",
               run_calls, null_video, nonblank_video, audio_callbacks, nonzero_audio);
        if (capture_directory && !captured) {
            puts("final frame could not be captured");
            result = 1;
        }
        retro_unload_game();
    }
    retro_deinit();
    if (audio_file && fclose(audio_file))
        result = 1;
    return result;
}
