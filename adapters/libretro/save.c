#define _POSIX_C_SOURCE 200809L
#include "save.h"
#include "sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Version, machine profile and flash geometry form the first eight bytes. */
static const uint8_t signature[] = {'G', 'S', 'F', 'L', 1, 1};
enum { PREFIX_BYTES = sizeof(signature) + 2, DIGEST_BYTES = 32, HEADER_BYTES = PREFIX_BYTES + 2 * DIGEST_BYTES };

/* 4, 8, 16 and 32 Mbit images are geometries 1 to 4. */
static uint8_t geometry(size_t bytes)
{
    static const size_t sizes[] = {GS_CART_BYTES, GS_CART_8MBIT_BYTES,
                                   GS_CART_16MBIT_BYTES, GS_CART_32MBIT_BYTES};
    for (uint8_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
        if (bytes == sizes[i])
            return (uint8_t)(i + 1);
    return 0;
}

static void save_prefix(const gs_save *save, uint8_t prefix[PREFIX_BYTES])
{
    memcpy(prefix, signature, sizeof(signature));
    prefix[sizeof(signature)] = geometry(save->bytes);
    prefix[sizeof(signature) + 1] = 0;
}

static bool restore(const gs_save *save, gs_machine *machine)
{
    int fd = open(save->path, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return errno == ENOENT;
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) ||
        info.st_size != (off_t)(HEADER_BYTES + save->bytes)) {
        close(fd);
        return false;
    }
    FILE *file = fdopen(fd, "rb");
    if (!file) {
        close(fd);
        return false;
    }
    uint8_t header[HEADER_BYTES], prefix[PREFIX_BYTES], digest[DIGEST_BYTES];
    save_prefix(save, prefix);
    uint8_t *payload = malloc(save->bytes);
    bool valid = payload && fread(header, 1, sizeof(header), file) == sizeof(header) &&
                 memcmp(header, prefix, PREFIX_BYTES) == 0 &&
                 memcmp(header + PREFIX_BYTES, save->content, DIGEST_BYTES) == 0 &&
                 fread(payload, 1, save->bytes, file) == save->bytes &&
                 fgetc(file) == EOF && !ferror(file) &&
                 lf_sha256_bytes(payload, save->bytes, digest) &&
                 memcmp(header + PREFIX_BYTES + DIGEST_BYTES, digest, DIGEST_BYTES) == 0;
    if (fclose(file))
        valid = false;
    if (valid)
        valid = gs_flash_restore(machine, payload, save->bytes) == GS_OK;
    free(payload);
    return valid;
}

bool gs_save_open(gs_save *save, const char *directory, gs_machine *machine,
                  const uint8_t *cart, size_t size)
{
    if (!directory || !*directory)
        return true;
    if (!geometry(size))
        return false;
    save->bytes = size;
    static const char prefix[] = "/geosatchel-";
    static const char suffix[] = ".gsf";
    static const char hex[] = "0123456789abcdef";
    size_t length = strlen(directory);
    size_t extra = sizeof(prefix) - 1 + 2 * DIGEST_BYTES + sizeof(suffix);
    if (length > SIZE_MAX - extra || !lf_sha256_bytes(cart, size, save->content))
        return false;
    save->path = malloc(length + extra);
    save->directory = strdup(directory);
    if (!save->path || !save->directory)
        return false;
    memcpy(save->path, directory, length);
    memcpy(save->path + length, prefix, sizeof(prefix) - 1);
    char *name = save->path + length + sizeof(prefix) - 1;
    for (size_t i = 0; i < DIGEST_BYTES; ++i) {
        *name++ = hex[save->content[i] >> 4];
        *name++ = hex[save->content[i] & 15];
    }
    memcpy(name, suffix, sizeof(suffix));
    return restore(save, machine);
}

/* Writes beside the target and renames over it, so a reader never sees half. */
static bool replace_file(const char *path, const char *directory,
                         const void *header, size_t header_bytes,
                         const void *payload, size_t bytes)
{
    static const char suffix[] = ".tmp.XXXXXX";
    size_t length = strlen(path);
    if (length > SIZE_MAX - sizeof(suffix))
        return false;
    char *temp = malloc(length + sizeof(suffix));
    if (!temp)
        return false;
    memcpy(temp, path, length);
    memcpy(temp + length, suffix, sizeof(suffix));
    int dir = open(directory, O_RDONLY | O_DIRECTORY);
    int fd = dir < 0 ? -1 : mkstemp(temp);
    FILE *file = fd < 0 ? NULL : fdopen(fd, "wb");
    bool ready = false;
    if (file) {
        ready = fwrite(header, 1, header_bytes, file) == header_bytes &&
                fwrite(payload, 1, bytes, file) == bytes &&
                fflush(file) == 0 && fsync(fd) == 0;
        if (fclose(file))
            ready = false;
    } else if (fd >= 0) {
        close(fd);
    }
    bool published = ready && rename(temp, path) == 0;
    if (fd >= 0 && !published)
        unlink(temp);
    bool durable = published && fsync(dir) == 0;
    if (dir >= 0)
        close(dir);
    free(temp);
    return durable;
}

bool gs_save_backup(const char *path, const char *directory)
{
    static const char suffix[] = ".before-state";
    if (!path)
        return true;
    FILE *file = fopen(path, "rb");
    if (!file)
        return errno == ENOENT;
    size_t limit = HEADER_BYTES + GS_CART_MAX_BYTES, length = strlen(path);
    uint8_t *data = malloc(limit);
    char *target = malloc(length + sizeof(suffix));
    size_t bytes = data ? fread(data, 1, limit, file) : 0;
    bool copied = data && target && !ferror(file);
    if (fclose(file))
        copied = false;
    if (copied) {
        memcpy(target, path, length);
        memcpy(target + length, suffix, sizeof(suffix));
        copied = replace_file(target, directory, data, 0, data, bytes);
    }
    free(data);
    free(target);
    return copied;
}

bool gs_save_flush(const gs_save *save, gs_machine *machine)
{
    if (!save->path || !gs_flash_changed(machine))
        return true;
    size_t bytes = 0;
    const uint8_t *payload = gs_flash_image(machine, &bytes);
    uint8_t header[HEADER_BYTES];
    save_prefix(save, header);
    memcpy(header + PREFIX_BYTES, save->content, DIGEST_BYTES);
    if (bytes != save->bytes ||
        !lf_sha256_bytes(payload, bytes, header + PREFIX_BYTES + DIGEST_BYTES))
        return false;
    if (!replace_file(save->path, save->directory, header, sizeof(header), payload, bytes))
        return false;
    gs_flash_mark_saved(machine);
    return true;
}

void gs_save_close(gs_save *save)
{
    free(save->directory);
    free(save->path);
    *save = (gs_save){0};
}

static const uint8_t console_signature[8] = {'G', 'S', 'C', 'F', 1};
enum { CONSOLE_HEADER = sizeof(console_signature) + 2 * DIGEST_BYTES };

bool gs_console_open(gs_console_file *console, const char *directory,
                     const uint8_t *firmware, size_t bytes)
{
    if (!directory || !*directory)
        return true;
    static const char name[] = "/geosatchel-console.gsc";
    size_t length = strlen(directory);
    if (length > SIZE_MAX - sizeof(name) || !lf_sha256_bytes(firmware, bytes, console->firmware))
        return false;
    console->path = malloc(length + sizeof(name));
    console->directory = strdup(directory);
    if (!console->path || !console->directory) {
        gs_console_close(console);
        return false;
    }
    memcpy(console->path, directory, length);
    memcpy(console->path + length, name, sizeof(name));
    return true;
}

/* Classifies in order, so a firmware mismatch is never mistaken for damage:
   the signature identifies the file, the firmware digest says whose it is, and
   only then is the state and its digest checked. */
gs_console_read gs_console_load(const gs_console_file *console,
                                uint8_t state[GS_CONSOLE_BYTES])
{
    if (!console->path)
        return GS_CONSOLE_ABSENT;
    int fd = open(console->path, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return errno == ENOENT ? GS_CONSOLE_ABSENT : GS_CONSOLE_DAMAGED;
    struct stat info;
    FILE *file = NULL;
    if (!fstat(fd, &info) && S_ISREG(info.st_mode) &&
        info.st_size == CONSOLE_HEADER + GS_CONSOLE_BYTES)
        file = fdopen(fd, "rb");
    if (!file) {
        close(fd);
        return GS_CONSOLE_DAMAGED;
    }
    uint8_t header[CONSOLE_HEADER], digest[DIGEST_BYTES];
    gs_console_read result = GS_CONSOLE_DAMAGED;
    if (fread(header, 1, sizeof(header), file) == sizeof(header) &&
        memcmp(header, console_signature, sizeof(console_signature)) == 0) {
        if (memcmp(header + sizeof(console_signature), console->firmware, DIGEST_BYTES) != 0)
            result = GS_CONSOLE_FOREIGN;
        else if (fread(state, 1, GS_CONSOLE_BYTES, file) == GS_CONSOLE_BYTES &&
                 fgetc(file) == EOF && !ferror(file) &&
                 lf_sha256_bytes(state, GS_CONSOLE_BYTES, digest) &&
                 memcmp(header + sizeof(console_signature) + DIGEST_BYTES, digest,
                        DIGEST_BYTES) == 0)
            result = GS_CONSOLE_READ;
    }
    /* A close error cannot make a foreign file ours: that verdict comes from the
       header, not from a complete read. A close error on our own file is damage. */
    if (fclose(file) && result != GS_CONSOLE_FOREIGN)
        result = GS_CONSOLE_DAMAGED;
    return result;
}

/* Keeps the first copy of a console file that is about to be replaced. The
   target is checked with lstat so a symlink is seen as a symlink, never as the
   regular file it points at; the source is read exactly and capped at 1 MiB. */
bool gs_console_backup(const char *path, const char *directory)
{
    static const char suffix[] = ".bak";
    enum { BACKUP_LIMIT = 1 << 20 };
    if (!path)
        return true;
    size_t length = strlen(path);
    if (length > SIZE_MAX - sizeof(suffix))
        return false;
    char *target = malloc(length + sizeof(suffix));
    if (!target)
        return false;
    memcpy(target, path, length);
    memcpy(target + length, suffix, sizeof(suffix));
    struct stat info;
    if (lstat(target, &info) == 0) {
        /* First writer wins: a regular file is kept; anything else fails. */
        free(target);
        return S_ISREG(info.st_mode);
    }
    if (errno != ENOENT) {
        free(target);
        return false;
    }
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        free(target);
        return errno == ENOENT;
    }
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        info.st_size > BACKUP_LIMIT) {
        close(fd);
        free(target);
        return false;
    }
    FILE *file = fdopen(fd, "rb");
    if (!file) {
        close(fd);
        free(target);
        return false;
    }
    size_t bytes = (size_t)info.st_size;
    uint8_t *data = malloc(bytes ? bytes : 1);
    bool copied = data && fread(data, 1, bytes, file) == bytes &&
                  fgetc(file) == EOF && !ferror(file);
    if (fclose(file))
        copied = false;
    if (copied)
        copied = replace_file(target, directory, data, 0, data, bytes);
    free(data);
    free(target);
    return copied;
}

bool gs_console_store(const gs_console_file *console,
                      const uint8_t state[GS_CONSOLE_BYTES])
{
    if (!console->path)
        return true;
    uint8_t header[CONSOLE_HEADER];
    memcpy(header, console_signature, sizeof(console_signature));
    memcpy(header + sizeof(console_signature), console->firmware, DIGEST_BYTES);
    return lf_sha256_bytes(state, GS_CONSOLE_BYTES,
                           header + sizeof(console_signature) + DIGEST_BYTES) &&
           replace_file(console->path, console->directory, header, sizeof(header),
                        state, GS_CONSOLE_BYTES);
}

void gs_console_close(gs_console_file *console)
{
    free(console->directory);
    free(console->path);
    *console = (gs_console_file){0};
}
