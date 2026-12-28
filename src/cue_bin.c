#include "cue_bin.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void extract_display_name(const char *cue_filepath, char *out, size_t max_len) {
    const char *slash = strrchr(cue_filepath, '/');
    const char *colon = strrchr(cue_filepath, ':');
    const char *base = cue_filepath;

    if (slash && (!colon || slash > colon)) {
        base = slash + 1;
    } else if (colon) {
        base = colon + 1;
    }

    snprintf(out, max_len, "%s", base);

    char *dot = strrchr(out, '.');
    if (dot) *dot = '\0';
}

int ps1_parse_cue(const char *cue_filepath, Ps1DiscImage *disc) {
    if (!cue_filepath || !disc) return -1;

    memset(disc, 0, sizeof(Ps1DiscImage));
    snprintf(disc->cue_path, sizeof(disc->cue_path), "%s", cue_filepath);
    extract_display_name(cue_filepath, disc->display_name, sizeof(disc->display_name));

    FILE *f = fopen(cue_filepath, "r");
    if (!f) return -1;

    char line[512];
    char bin_name[256] = {0};

    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;

        if (strncasecmp(p, "FILE", 4) == 0 && (p[4] == ' ' || p[4] == '\t')) {
            p += 4;
            while (*p && isspace((unsigned char)*p)) p++;

            if (*p == '"') {
                char *q1 = p + 1;
                char *q2 = strchr(q1, '"');
                if (q2 && q2 > q1) {
                    size_t len = (size_t)(q2 - q1);
                    if (len >= sizeof(bin_name)) len = sizeof(bin_name) - 1;
                    memcpy(bin_name, q1, len);
                    bin_name[len] = '\0';
                    break;
                }
            } else {
                char *end = p;
                while (*end && !isspace((unsigned char)*end)) end++;
                if (end > p) {
                    size_t len = (size_t)(end - p);
                    if (len >= sizeof(bin_name)) len = sizeof(bin_name) - 1;
                    memcpy(bin_name, p, len);
                    bin_name[len] = '\0';
                    break;
                }
            }
        }
    }
    fclose(f);

    if (bin_name[0] == '\0') return -2;

    char dir_prefix[512];
    snprintf(dir_prefix, sizeof(dir_prefix), "%s", cue_filepath);
    char *slash = strrchr(dir_prefix, '/');
    char *colon = strrchr(dir_prefix, ':');
    char *sep = NULL;

    if (slash && (!colon || slash > colon)) {
        sep = slash;
    } else if (colon) {
        sep = colon;
    }

    if (sep) {
        *(sep + 1) = '\0';
        int written = snprintf(disc->bin_path, sizeof(disc->bin_path), "%s%s", dir_prefix, bin_name);
        if (written < 0 || (size_t)written >= sizeof(disc->bin_path)) {
            return -5;
        }
    } else {
        snprintf(disc->bin_path, sizeof(disc->bin_path), "%s", bin_name);
    }

    FILE *bin_f = fopen(disc->bin_path, "rb");
    if (!bin_f) return -3;

    if (fseek(bin_f, 0, SEEK_END) != 0) {
        fclose(bin_f);
        return -4;
    }

    long size = ftell(bin_f);
    fclose(bin_f);

    if (size <= 0) return -4;

    disc->total_sectors = (uint32_t)(size / PS1_RAW_SECTOR_SIZE);
    disc->bin_size_mb = (uint32_t)(((unsigned long)size + (512UL * 1024UL)) / (1024UL * 1024UL));

    return 0;
}

int ps1_read_data_sector(FILE *bin_fp, uint32_t lba, uint8_t *out_2048) {
    if (!bin_fp || !out_2048) return -1;

    uint8_t raw[PS1_RAW_SECTOR_SIZE];
    long offset = (long)lba * PS1_RAW_SECTOR_SIZE;
    if (fseek(bin_fp, offset, SEEK_SET) != 0) return -2;
    if (fread(raw, 1, PS1_RAW_SECTOR_SIZE, bin_fp) != PS1_RAW_SECTOR_SIZE) return -3;

    size_t data_offset = PS1_DATA_OFFSET;
    if (raw[0] == 0x00 && raw[1] == 0xFF && raw[11] == 0x00 && raw[15] == 0x01) {
        data_offset = 16;
    }

    memcpy(out_2048, raw + data_offset, PS1_DATA_SIZE);
    return 0;
}

int ps1_extract_game_id(Ps1DiscImage *disc) {
    if (!disc || disc->bin_path[0] == '\0') return -1;

    FILE *bin_f = fopen(disc->bin_path, "rb");
    if (!bin_f) return -1;

    uint8_t sector[PS1_DATA_SIZE];
    snprintf(disc->game_id, sizeof(disc->game_id), "DESCONHECIDO");

    uint32_t max_lba = (disc->total_sectors < 64) ? disc->total_sectors : 64;
    for (uint32_t lba = 16; lba < max_lba; lba++) {
        if (ps1_read_data_sector(bin_f, lba, sector) != 0) continue;

        for (int i = 0; i <= PS1_DATA_SIZE - 12; i++) {
            if (memcmp(&sector[i], "BOOT", 4) != 0) continue;

            int after = i + 4;
            while (after < PS1_DATA_SIZE && (sector[after] == ' ' || sector[after] == '\t')) {
                after++;
            }
            if (after >= PS1_DATA_SIZE || sector[after] != '=') continue;

            size_t copy_len = (size_t)(PS1_DATA_SIZE - i);
            if (copy_len > 63) copy_len = 63;

            char buf[64];
            memcpy(buf, &sector[i], copy_len);
            buf[copy_len] = '\0';

            char *p = strchr(buf, '=');
            if (!p) continue;
            p++;
            while (*p && isspace((unsigned char)*p)) p++;

            if (strncasecmp(p, "cdrom0:", 7) == 0) {
                p += 7;
            } else if (strncasecmp(p, "cdrom:", 6) == 0) {
                p += 6;
            } else {
                continue;
            }

            while (*p == '\\' || *p == '/') p++;

            int k = 0;
            while (p[k] && p[k] != ';' && !isspace((unsigned char)p[k]) && k < (int)sizeof(disc->game_id) - 1) {
                disc->game_id[k] = p[k];
                k++;
            }
            if (k > 0) {
                disc->game_id[k] = '\0';
                fclose(bin_f);
                return 0;
            }
        }
    }

    fclose(bin_f);
    return -2;
}
