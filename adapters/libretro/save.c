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
    static const char suffix[] = ".tmp.XXXXXX";
    size_t length = strlen(save->path);
    if (length > SIZE_MAX - sizeof(suffix))
        return false;
    char *temp = malloc(length + sizeof(suffix));
    if (!temp)
        return false;
    memcpy(temp, save->path, length);
    memcpy(temp + length, suffix, sizeof(suffix));
    int dir = open(save->directory, O_RDONLY | O_DIRECTORY);
    int fd = dir < 0 ? -1 : mkstemp(temp);
    FILE *file = fd < 0 ? NULL : fdopen(fd, "wb");
    bool ready = false;
    if (file) {
        ready = fwrite(header, 1, sizeof(header), file) == sizeof(header) &&
                fwrite(payload, 1, bytes, file) == bytes &&
                fflush(file) == 0 && fsync(fd) == 0;
        if (fclose(file))
            ready = false;
    } else if (fd >= 0) {
        close(fd);
    }
    bool published = ready && rename(temp, save->path) == 0;
    if (fd >= 0 && !published)
        unlink(temp);
    bool durable = published && fsync(dir) == 0;
    if (dir >= 0)
        close(dir);
    free(temp);
    if (durable)
        gs_flash_mark_saved(machine);
    return durable;
}

void gs_save_close(gs_save *save)
{
    free(save->directory);
    free(save->path);
    *save = (gs_save){0};
}
