#include <libretro.h>

#include "geosatchel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static const struct retro_variable *reported;

static bool frontend(unsigned command, void *data)
{
    if (command == RETRO_ENVIRONMENT_SET_VARIABLES) {
        reported = data;
        return true;
    }
    return false;
}

/* Bounded "key = \"value\"" reader. Skips blank lines and comments, and
   rejects overlong lines and values larger than the destination. */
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
   prefix; the five options live only in the core's SET_VARIABLES array. */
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
    const char *path = argv[1];
    char value[256];

    CHECK(info_value(path, "display_name", value, sizeof value));
    CHECK(strcmp(value, "geosatchel") == 0);
    CHECK(info_value(path, "corename", value, sizeof value));
    CHECK(strcmp(value, "geosatchel") == 0);
    CHECK(info_value(path, "supported_extensions", value, sizeof value));
    CHECK(strcmp(value, "ngc|ngp") == 0);
    CHECK(info_value(path, "display_version", value, sizeof value));
    CHECK(strcmp(value, GS_EXPECTED_VERSION) == 0);
    CHECK(info_value(path, "systemname", value, sizeof value));
    CHECK(strcmp(value, "SNK Neo Geo Pocket Color") == 0);
    CHECK(info_value(path, "systemid", value, sizeof value));
    CHECK(strcmp(value, "neo_geo_pocket") == 0);
    CHECK(info_value(path, "core_options", value, sizeof value));
    CHECK(strcmp(value, "true") == 0);
    CHECK(info_value(path, "firmware_count", value, sizeof value));
    CHECK(strcmp(value, "1") == 0);
    CHECK(info_value(path, "firmware0_path", value, sizeof value));
    CHECK(strcmp(value, GS_FIRMWARE_NAME) == 0);
    CHECK(info_value(path, "firmware0_opt", value, sizeof value));
    CHECK(strcmp(value, "false") == 0);

    CHECK(retro_api_version() == RETRO_API_VERSION);
    retro_set_environment(frontend);
    CHECK(reported != NULL);

    struct retro_system_info system;
    retro_get_system_info(&system);
    CHECK(info_value(path, "corename", value, sizeof value));
    CHECK(strcmp(value, system.library_name) == 0);
    CHECK(info_value(path, "supported_extensions", value, sizeof value));
    CHECK(strcmp(value, system.valid_extensions) == 0);
    CHECK(info_value(path, "display_version", value, sizeof value));
    CHECK(strcmp(value, system.library_version) == 0);

    static const struct {
        const char *key;
        const char *value;
    } expected[] = {
        {"geosatchel_console_memory", "Remember console settings; enabled|disabled"},
        {"geosatchel_auto_power", "Power on at launch; enabled|disabled"},
        {"geosatchel_clock", "Console clock at launch; host|fixed"},
        {"geosatchel_language", "Console language; firmware|english|japanese"},
        {"geosatchel_power_button", "Pocket Power button; r3|l3|r2|l2|r|l|select|disabled"},
    };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        CHECK(reported[i].key && reported[i].value);
        CHECK(strcmp(reported[i].key, expected[i].key) == 0);
        CHECK(strcmp(reported[i].value, expected[i].value) == 0);
    }
    CHECK(reported[sizeof(expected) / sizeof(expected[0])].key == NULL);

    CHECK(!info_has_prefix(path, "geosatchel_"));

    puts("libretro-info: .info matches identity, extensions, firmware and five options");
    return 0;
}
