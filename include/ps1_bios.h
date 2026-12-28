#ifndef PS1_BIOS_H
#define PS1_BIOS_H

#include <stdint.h>

#define PS1_BIOS_SIZE 524288U

typedef struct {
    int found;
    int valid;
    int loaded;
    char path[512];
    char filename[64];
    char version[64];
    char region[16];
    uint32_t file_size;
    uint32_t crc32;
    uint32_t entry_word;
} Ps1BiosInfo;

void ps1_bios_init(Ps1BiosInfo *info);
int ps1_bios_auto_load(Ps1BiosInfo *info);
const uint8_t *ps1_bios_get_rom(void);

#endif
