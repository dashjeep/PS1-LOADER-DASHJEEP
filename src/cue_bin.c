#include "cue_bin.h"
#include <string.h>
#include <stdlib.h>

static void extract_display_name(const char *cue_filepath, char *out, size_t max_len) {
    const char *base = strrchr(cue_filepath, '/');
    if (!base) base = strrchr(cue_filepath, ':');
    base = base ? base + 1 : cue_filepath;

    strncpy(out, base, max_len - 1);
    out[max_len - 1] = '\0';

    char *dot = strrchr(out, '.');
    if (dot) *dot = '\0';
}

int ps1_parse_cue(const char *cue_filepath, Ps1DiscImage *disc) {
    memset(disc, 0, sizeof(Ps1DiscImage));
    strncpy(disc->cue_path, cue_filepath, sizeof(disc->cue_path) - 1);
    extract_display_name(cue_filepath, disc->display_name, sizeof(disc->display_name));

    FILE *f = fopen(cue_filepath, "r");
    if (!f) return -1;

    char line[512];
    char bin_name[256] = {0};

    while (fgets(line, sizeof(line), f)) {
        char *file_tag = strstr(line, "FILE ");
        if (file_tag) {
            char *q1 = strchr(file_tag, '"');
            if (q1) {
                char *q2 = strchr(q1 + 1, '"');
                if (q2 && (q2 - q1 - 1) < (int)sizeof(bin_name)) {
                    strncpy(bin_name, q1 + 1, q2 - q1 - 1);
                    bin_name[q2 - q1 - 1] = '\0';
                    break;
                }
            }
        }
    }
    fclose(f);

    if (bin_name[0] == '\0') return -2;

    strncpy(disc->bin_path, cue_filepath, sizeof(disc->bin_path) - 1);
    char *last_slash = strrchr(disc->bin_path, '/');
    if (!last_slash) last_slash = strrchr(disc->bin_path, ':');

    if (last_slash) {
        *(last_slash + 1) = '\0';
        strncat(disc->bin_path, bin_name, sizeof(disc->bin_path) - strlen(disc->bin_path) - 1);
    } else {
        strncpy(disc->bin_path, bin_name, sizeof(disc->bin_path) - 1);
    }

    FILE *bin_f = fopen(disc->bin_path, "rb");
    if (!bin_f) return -3;

    fseek(bin_f, 0, SEEK_END);
    long size = ftell(bin_f);
    disc->total_sectors = (uint32_t)(size / PS1_RAW_SECTOR_SIZE);
    disc->bin_size_mb = (uint32_t)(size / (1024 * 1024));
    fclose(bin_f);

    return 0;
}

int ps1_read_data_sector(FILE *bin_fp, uint32_t lba, uint8_t *out_2048) {
    if (!bin_fp || !out_2048) return -1;
    long offset = ((long)lba * PS1_RAW_SECTOR_SIZE) + PS1_DATA_OFFSET;
    if (fseek(bin_fp, offset, SEEK_SET) != 0) return -2;
    size_t read_bytes = fread(out_2048, 1, PS1_DATA_SIZE, bin_fp);
    return (read_bytes == PS1_DATA_SIZE) ? 0 : -3;
}

int ps1_extract_game_id(Ps1DiscImage *disc) {
    FILE *bin_f = fopen(disc->bin_path, "rb");
    if (!bin_f) return -1;

    uint8_t sector[PS1_DATA_SIZE];
    strcpy(disc->game_id, "DESCONHECIDO");

    for (uint32_t lba = 16; lba < 40 && lba < disc->total_sectors; lba++) {
        if (ps1_read_data_sector(bin_f, lba, sector) == 0) {
            for (int i = 0; i < PS1_DATA_SIZE - 16; i++) {
                if (memcmp(&sector[i], "BOOT", 4) == 0) {
                    char buf[64] = {0};
                    memcpy(buf, &sector[i], 48);
                    char *cdrom = strstr(buf, "cdrom:");
                    if (cdrom) {
                        cdrom += 6;
                        while (*cdrom == '\\' || *cdrom == '/') cdrom++;
                        int k = 0;
                        while (cdrom[k] && cdrom[k] != ';' && cdrom[k] != '\r' && cdrom[k] != '\n' && k < 20) {
                            disc->game_id[k] = cdrom[k];
                            k++;
                        }
                        disc->game_id[k] = '\0';
                        fclose(bin_f);
                        return 0;
                    }
                }
            }
        }
    }

    fclose(bin_f);
    return -2;
}
