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
static const uint8_t signature[] = {'G', 'S', 'F', 'L', 1, 1, 1, 0};
enum { DIGEST_BYTES = 32, HEADER_BYTES = sizeof(signature) + 2 * DIGEST_BYTES };

static bool restore(const gs_save *save, gs_machine *machine)
{
    int fd = open(save->path, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return errno == ENOENT;
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) ||
        info.st_size != HEADER_BYTES + GS_CART_BYTES) {
        close(fd);
        return false;
    }
    FILE *file = fdopen(fd, "rb");
    if (!file) {
        close(fd);
        return false;
    }
    uint8_t header[HEADER_BYTES], digest[DIGEST_BYTES];
    uint8_t *payload = malloc(GS_CART_BYTES);
    bool valid = payload && fread(header, 1, sizeof(header), file) == sizeof(header) &&
                 memcmp(header, signature, sizeof(signature)) == 0 &&
                 memcmp(header + sizeof(signature), save->content, DIGEST_BYTES) == 0 &&
                 fread(payload, 1, GS_CART_BYTES, file) == GS_CART_BYTES &&
                 fgetc(file) == EOF && !ferror(file) &&
                 lf_sha256_bytes(payload, GS_CART_BYTES, digest) &&
                 memcmp(header + sizeof(signature) + DIGEST_BYTES, digest, DIGEST_BYTES) == 0;
    if (fclose(file))
        valid = false;
    if (valid)
        valid = gs_flash_restore(machine, payload, GS_CART_BYTES) == GS_OK;
    free(payload);
    return valid;
}

bool gs_save_open(gs_save *save, const char *directory, gs_machine *machine,
                  const uint8_t *cart, size_t size)
{
    if (!directory || !*directory)
        return true;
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
    memcpy(header, signature, sizeof(signature));
    memcpy(header + sizeof(signature), save->content, DIGEST_BYTES);
    if (bytes != GS_CART_BYTES ||
        !lf_sha256_bytes(payload, bytes, header + sizeof(signature) + DIGEST_BYTES))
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
