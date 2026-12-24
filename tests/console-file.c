/* The console file is shared by every cartridge, so damage, truncation and a
   different firmware must all be refused rather than restored. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* mkdtemp */
#include "save.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static void rewrite(const char *path, const uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");
    CHECK(file && fwrite(bytes, 1, size, file) == size && !fclose(file));
}

static void with_suffix(const char *path, const char *suffix, char *out, size_t size)
{
    int length = snprintf(out, size, "%s%s", path, suffix);
    CHECK(length > 0 && (size_t)length < size);
}

static void expect_bytes(const char *path, const uint8_t *bytes, size_t size)
{
    static uint8_t read_back[GS_CONSOLE_BYTES + 128];
    FILE *file = fopen(path, "rb");
    CHECK(file);
    size_t got = fread(read_back, 1, sizeof(read_back), file);
    CHECK(!fclose(file) && got == size && memcmp(read_back, bytes, size) == 0);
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
    /* The signature, the state digest and the state itself are damage; only a
       changed firmware digest (the first byte at offset 8) is foreign. */
    static const size_t damage[] = {0, 4, 40, 72};
    for (size_t i = 0; i < sizeof(damage) / sizeof(damage[0]); ++i) {
        file_bytes[damage[i]] ^= 1;
        rewrite(console.path, file_bytes, size);
        CHECK(gs_console_load(&console, read) == GS_CONSOLE_DAMAGED);
        file_bytes[damage[i]] ^= 1;
    }
    file_bytes[size - 1] ^= 1;
    rewrite(console.path, file_bytes, size);
    CHECK(gs_console_load(&console, read) == GS_CONSOLE_DAMAGED);
    file_bytes[size - 1] ^= 1;
    file_bytes[8] ^= 1;
    rewrite(console.path, file_bytes, size);
    CHECK(gs_console_load(&console, read) == GS_CONSOLE_FOREIGN);
    file_bytes[8] ^= 1;
    rewrite(console.path, file_bytes, size);

    rewrite(console.path, file_bytes, size - 1);
    CHECK(gs_console_load(&console, read) == GS_CONSOLE_DAMAGED);
    file_bytes[size] = 0x00;
    rewrite(console.path, file_bytes, size + 1);
    CHECK(gs_console_load(&console, read) == GS_CONSOLE_DAMAGED);
    rewrite(console.path, file_bytes, size);

    gs_console_file different = {0};
    CHECK(gs_console_open(&different, root, other, sizeof(other)));
    CHECK(gs_console_load(&different, read) == GS_CONSOLE_FOREIGN);

    /* The backup is first-writer-wins and fails closed on a non-regular
       target. A missing source is success and creates nothing. */
    char backup[1200], missing[1200], missing_backup[1200];
    with_suffix(console.path, ".bak", backup, sizeof backup);
    with_suffix(console.path, "-missing", missing, sizeof missing);
    with_suffix(missing, ".bak", missing_backup, sizeof missing_backup);
    CHECK(gs_console_backup(missing, root));
    struct stat info;
    CHECK(lstat(missing_backup, &info) != 0 && errno == ENOENT);

    /* A damaged file is copied byte-for-byte before it is replaced. */
    static uint8_t damaged[GS_CONSOLE_BYTES + 128];
    file_bytes[0] ^= 1;
    rewrite(console.path, file_bytes, size);
    memcpy(damaged, file_bytes, size);
    CHECK(gs_console_backup(console.path, root));
    expect_bytes(backup, damaged, size);

    /* A second call after the source changes leaves the first backup alone. */
    file_bytes[0] ^= 1;
    rewrite(console.path, file_bytes, size);
    CHECK(gs_console_backup(console.path, root));
    expect_bytes(backup, damaged, size);

    /* A symlink at the target is not followed; the link's own target is
       untouched and the call fails closed. */
    CHECK(!unlink(backup));
    char link_target[1200];
    with_suffix(console.path, "-target", link_target, sizeof link_target);
    static const uint8_t marker[] = "link target";
    rewrite(link_target, marker, sizeof marker);
    CHECK(!symlink(link_target, backup));
    CHECK(!gs_console_backup(console.path, root));
    expect_bytes(link_target, marker, sizeof marker);
    CHECK(!unlink(backup));

    /* An unwritable directory makes preservation impossible: refuse. */
    struct stat root_info;
    CHECK(!stat(root, &root_info));
    CHECK(!chmod(root, 0555));
    CHECK(!gs_console_backup(console.path, root));
    CHECK(!chmod(root, root_info.st_mode & 07777));
    CHECK(lstat(backup, &info) != 0 && errno == ENOENT);

    CHECK(!unlink(console.path) && !unlink(link_target) && !rmdir(root));
    gs_console_close(&different);
    gs_console_close(&console);
    puts("console file: round trip, classification, backup and firmware mismatch passed");
    return 0;
}
