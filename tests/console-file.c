/* The console file is shared by every cartridge, so damage, truncation and a
   different firmware must all be refused rather than restored. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* mkdtemp */
#include "save.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static void rewrite(const char *path, const uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");
    CHECK(file && fwrite(bytes, 1, size, file) == size && !fclose(file));
}

int main(void)
{
    char root[] = "/tmp/geosatchel-console-XXXXXX";
    CHECK(mkdtemp(root));
    static const uint8_t firmware[] = "one firmware", other[] = "another one";
    static uint8_t state[GS_CONSOLE_BYTES], read[GS_CONSOLE_BYTES];
    static uint8_t file_bytes[GS_CONSOLE_BYTES + 128];
    for (size_t i = 0; i < sizeof(state); ++i)
        state[i] = (uint8_t)(i * 7);

    gs_console_file none = {0};
    CHECK(gs_console_open(&none, NULL, firmware, sizeof(firmware)));
    CHECK(gs_console_load(&none, read) == GS_CONSOLE_ABSENT);
    CHECK(gs_console_store(&none, state));

    gs_console_file console = {0};
    CHECK(gs_console_open(&console, root, firmware, sizeof(firmware)));
    CHECK(gs_console_load(&console, read) == GS_CONSOLE_ABSENT);
    CHECK(gs_console_store(&console, state));
    CHECK(gs_console_load(&console, read) == GS_CONSOLE_READ);
    CHECK(memcmp(state, read, sizeof(state)) == 0);

    FILE *file = fopen(console.path, "rb");
    CHECK(file);
    size_t size = fread(file_bytes, 1, sizeof(file_bytes), file);
    CHECK(!fclose(file) && size > GS_CONSOLE_BYTES);
    static const size_t damage[] = {0, 4, 8, 40, 72, GS_CONSOLE_BYTES};
    for (size_t i = 0; i < sizeof(damage) / sizeof(damage[0]); ++i) {
        file_bytes[damage[i]] ^= 1;
        rewrite(console.path, file_bytes, size);
        CHECK(gs_console_load(&console, read) == GS_CONSOLE_REFUSED);
        file_bytes[damage[i]] ^= 1;
    }
    rewrite(console.path, file_bytes, size - 1);
    CHECK(gs_console_load(&console, read) == GS_CONSOLE_REFUSED);
    rewrite(console.path, file_bytes, size);

    gs_console_file different = {0};
    CHECK(gs_console_open(&different, root, other, sizeof(other)));
    CHECK(gs_console_load(&different, read) == GS_CONSOLE_REFUSED);

    CHECK(!unlink(console.path) && !rmdir(root));
    gs_console_close(&different);
    gs_console_close(&console);
    puts("console file: round trip, damage and firmware mismatch passed");
    return 0;
}
