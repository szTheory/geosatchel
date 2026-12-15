#ifndef GS_RETRO_SAVE_H
#define GS_RETRO_SAVE_H

#include "geosatchel.h"

typedef struct {
    char *directory;
    char *path;
    size_t bytes;
    uint8_t content[32];
} gs_save;

bool gs_save_open(gs_save *save, const char *directory, gs_machine *machine,
                  const uint8_t *cart, size_t size);
bool gs_save_flush(const gs_save *save, gs_machine *machine);
void gs_save_close(gs_save *save);

#endif
