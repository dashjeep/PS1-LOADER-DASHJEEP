#ifndef CUE_BIN_H
#define CUE_BIN_H

#include <stdint.h>
#include <stdio.h>

#define PS1_RAW_SECTOR_SIZE 2352
#define PS1_DATA_OFFSET     24
#define PS1_DATA_SIZE       2048

typedef struct {
    char cue_path[512];
    char bin_path[512];
    char display_name[64];
    char game_id[32];
    uint32_t total_sectors;
    uint32_t bin_size_mb;
} Ps1DiscImage;

int ps1_parse_cue(const char *cue_filepath, Ps1DiscImage *disc);
int ps1_read_data_sector(FILE *bin_fp, uint32_t lba, uint8_t *out_2048);
int ps1_extract_game_id(Ps1DiscImage *disc);

#endif
