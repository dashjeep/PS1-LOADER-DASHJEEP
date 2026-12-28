#ifndef CUE_BIN_H
#define CUE_BIN_H

#include <stdint.h>
#include <stdio.h>

#define PS1_RAW_SECTOR_SIZE  2352
#define PS1_ISO_SECTOR_SIZE  2048
#define PS1_DATA_OFFSET_M2   24
#define PS1_DATA_OFFSET_M1   16
#define PS1_DATA_SIZE        2048

typedef struct {
    char cue_path[512];
    char bin_path[512];
    char display_name[64];
    char game_id[32];
    char boot_path[128];
    char region[16];

    uint32_t sector_size;
    uint32_t total_sectors;
    uint32_t total_size_mb;
    uint16_t bin_count;
    uint16_t track_count;
    uint16_t data_track_count;
    uint16_t audio_track_count;

    int cnf_found;
    uint32_t cnf_tcb;
    uint32_t cnf_event;
    uint32_t cnf_stack;

    int exe_valid;
    uint32_t exe_file_lba;
    uint32_t exe_file_size;
    uint32_t exe_pc;
    uint32_t exe_gp;
    uint32_t exe_load_addr;
    uint32_t exe_text_size;
    uint32_t exe_sp_base;
    uint32_t exe_sp_offset;
} Ps1DiscImage;

int ps1_parse_cue(const char *cue_filepath, Ps1DiscImage *disc);
int ps1_read_data_sector(FILE *bin_fp, uint32_t lba, uint32_t sector_size, uint8_t *out_2048);
int ps1_inspect_disc(Ps1DiscImage *disc);

#endif
