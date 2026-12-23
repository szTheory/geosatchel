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
/* Copies the file to "<path>.before-state". A missing file is not a failure. */
bool gs_save_backup(const char *path, const char *directory);

/* One powered-off console per save directory, shared by every cartridge and
   tied to the firmware that wrote it. */
typedef struct {
    char *directory;
    char *path;
    uint8_t firmware[32];
} gs_console_file;

/* Why a saved console was not restored. A foreign file is structurally sound
   but was written by other firmware; a damaged one failed a format check. */
typedef enum {
    GS_CONSOLE_ABSENT,
    GS_CONSOLE_READ,
    GS_CONSOLE_FOREIGN,
    GS_CONSOLE_DAMAGED
} gs_console_read;

bool gs_console_open(gs_console_file *console, const char *directory,
                     const uint8_t *firmware, size_t bytes);
gs_console_read gs_console_load(const gs_console_file *console,
                                uint8_t state[GS_CONSOLE_BYTES]);
bool gs_console_store(const gs_console_file *console,
                      const uint8_t state[GS_CONSOLE_BYTES]);
/* Copies the console file to "<path>.bak" before it may be replaced. The first
   backup wins: an existing regular file is kept untouched, and any other entry
   at the target (a symlink, directory or device) fails closed. A missing source
   is success, because there is nothing to preserve. */
bool gs_console_backup(const char *path, const char *directory);
void gs_console_close(gs_console_file *console);

#endif
