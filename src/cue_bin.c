#include "cue_bin.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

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

static int build_sibling_path(const char *cue_filepath, const char *filename, char *out, size_t max_len) {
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

    int written;
    if (sep) {
        *(sep + 1) = '\0';
        written = snprintf(out, max_len, "%s%s", dir_prefix, filename);
    } else {
        written = snprintf(out, max_len, "%s", filename);
    }

    return (written >= 0 && (size_t)written < max_len) ? 0 : -1;
}

static int parse_cue_file_name(const char *line_after_file, char *out_name, size_t max_len) {
    const char *p = line_after_file;
    while (*p && isspace((unsigned char)*p)) p++;

    if (*p == '"') {
        const char *q1 = p + 1;
        const char *q2 = strchr(q1, '"');
        if (!q2 || q2 <= q1) return -1;
        size_t len = (size_t)(q2 - q1);
        if (len >= max_len) len = max_len - 1;
        memcpy(out_name, q1, len);
        out_name[len] = '\0';
        return 0;
    }

    const char *end = p;
    while (*end && !isspace((unsigned char)*end)) end++;
    if (end <= p) return -1;

    size_t len = (size_t)(end - p);
    if (len >= max_len) len = max_len - 1;
    memcpy(out_name, p, len);
    out_name[len] = '\0';
    return 0;
}

int ps1_parse_cue(const char *cue_filepath, Ps1DiscImage *disc) {
    if (!cue_filepath || !disc) return -1;

    memset(disc, 0, sizeof(Ps1DiscImage));
    disc->sector_size = PS1_RAW_SECTOR_SIZE;
    snprintf(disc->cue_path, sizeof(disc->cue_path), "%s", cue_filepath);
    snprintf(disc->game_id, sizeof(disc->game_id), "DESCONHECIDO");
    snprintf(disc->region, sizeof(disc->region), "DESC.");
    extract_display_name(cue_filepath, disc->display_name, sizeof(disc->display_name));

    FILE *f = fopen(cue_filepath, "r");
    if (!f) return -1;

    char line[512];
    uint64_t total_bytes = 0;
    int first_data_sector_set = 0;
    int first_line = 1;

    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        if (first_line) {
            if ((unsigned char)p[0] == 0xEF &&
                (unsigned char)p[1] == 0xBB &&
                (unsigned char)p[2] == 0xBF) {
                p += 3;
            }
            first_line = 0;
        }

        while (*p && isspace((unsigned char)*p)) p++;

        if (strncasecmp(p, "FILE", 4) == 0 && (p[4] == ' ' || p[4] == '\t')) {
            char bin_name[256];
            if (parse_cue_file_name(p + 4, bin_name, sizeof(bin_name)) == 0) {
                char full_bin[512];
                if (build_sibling_path(cue_filepath, bin_name, full_bin, sizeof(full_bin)) == 0) {
                    if (disc->bin_count == 0) {
                        snprintf(disc->bin_path, sizeof(disc->bin_path), "%s", full_bin);
                    }
                    disc->bin_count++;

                    FILE *bf = fopen(full_bin, "rb");
                    if (bf) {
                        if (fseek(bf, 0, SEEK_END) == 0) {
                            long sz = ftell(bf);
                            if (sz > 0) {
                                total_bytes += (uint64_t)sz;
                                if (disc->bin_count == 1) {
                                    disc->total_sectors = (uint32_t)((uint64_t)sz / PS1_RAW_SECTOR_SIZE);
                                }
                            }
                        }
                        fclose(bf);
                    }
                } else {
                    fclose(f);
                    return -5;
                }
            }
        } else if (strncasecmp(p, "TRACK", 5) == 0 && (p[5] == ' ' || p[5] == '\t')) {
            p += 5;
            while (*p && isspace((unsigned char)*p)) p++;
            while (*p && isdigit((unsigned char)*p)) p++;
            while (*p && isspace((unsigned char)*p)) p++;

            disc->track_count++;
            if (strncasecmp(p, "AUDIO", 5) == 0) {
                disc->audio_track_count++;
            } else {
                disc->data_track_count++;
                if (!first_data_sector_set) {
                    if (strstr(p, "2048") != NULL) {
                        disc->sector_size = PS1_ISO_SECTOR_SIZE;
                    } else {
                        disc->sector_size = PS1_RAW_SECTOR_SIZE;
                    }
                    first_data_sector_set = 1;
                }
            }
        }
    }

    fclose(f);

    if (disc->bin_count == 0 || disc->bin_path[0] == '\0') return -2;

    FILE *check_f = fopen(disc->bin_path, "rb");
    if (!check_f) return -3;
    if (fseek(check_f, 0, SEEK_END) == 0) {
        long sz = ftell(check_f);
        if (sz > 0) {
            disc->total_sectors = (uint32_t)((uint64_t)sz / disc->sector_size);
        }
    }
    fclose(check_f);

    if (disc->total_sectors == 0 || total_bytes == 0) return -4;

    disc->total_size_mb = (uint32_t)((total_bytes + (512ULL * 1024ULL)) / (1024ULL * 1024ULL));
    return 0;
}

int ps1_read_data_sector(FILE *bin_fp, uint32_t lba, uint32_t sector_size, uint8_t *out_2048) {
    if (!bin_fp || !out_2048) return -1;

    if (sector_size == PS1_ISO_SECTOR_SIZE) {
        long offset = (long)((uint64_t)lba * PS1_ISO_SECTOR_SIZE);
        if (fseek(bin_fp, offset, SEEK_SET) != 0) return -2;
        return (fread(out_2048, 1, PS1_DATA_SIZE, bin_fp) == PS1_DATA_SIZE) ? 0 : -3;
    }

    uint8_t raw[PS1_RAW_SECTOR_SIZE];
    long offset = (long)((uint64_t)lba * PS1_RAW_SECTOR_SIZE);
    if (fseek(bin_fp, offset, SEEK_SET) != 0) return -2;
    if (fread(raw, 1, PS1_RAW_SECTOR_SIZE, bin_fp) != PS1_RAW_SECTOR_SIZE) return -3;

    size_t data_offset = PS1_DATA_OFFSET_M2;
    if (raw[0] == 0x00 && raw[1] == 0xFF && raw[11] == 0x00 && raw[15] == 0x01) {
        data_offset = PS1_DATA_OFFSET_M1;
    }

    memcpy(out_2048, raw + data_offset, PS1_DATA_SIZE);
    return 0;
}

static int iso9660_find_in_dir(FILE *bin_fp, uint32_t sector_size, uint32_t max_sectors,
                               uint32_t dir_lba, uint32_t dir_size, const char *target_name,
                               uint32_t *out_lba, uint32_t *out_size, uint8_t *out_flags) {
    uint8_t sector[PS1_DATA_SIZE];
    uint32_t num_sectors = (dir_size + PS1_DATA_SIZE - 1) / PS1_DATA_SIZE;
    if (num_sectors == 0) num_sectors = 1;
    if (num_sectors > 32) num_sectors = 32;

    for (uint32_t s = 0; s < num_sectors; s++) {
        uint32_t cur_lba = dir_lba + s;
        if (cur_lba >= max_sectors) break;
        if (ps1_read_data_sector(bin_fp, cur_lba, sector_size, sector) != 0) break;

        uint32_t pos = 0;
        while (pos < PS1_DATA_SIZE) {
            uint8_t rec_len = sector[pos];
            if (rec_len == 0) break;
            if (rec_len < 34 || pos + rec_len > PS1_DATA_SIZE) break;

            uint8_t name_len = sector[pos + 32];
            if (33 + name_len <= rec_len) {
                char entry_name[128];
                size_t copy_len = name_len;
                if (copy_len >= sizeof(entry_name)) copy_len = sizeof(entry_name) - 1;
                memcpy(entry_name, &sector[pos + 33], copy_len);
                entry_name[copy_len] = '\0';

                char *semi = strchr(entry_name, ';');
                if (semi) *semi = '\0';

                if (strcasecmp(entry_name, target_name) == 0) {
                    *out_lba = read_le32(&sector[pos + 2]);
                    *out_size = read_le32(&sector[pos + 10]);
                    *out_flags = sector[pos + 25];
                    return 0;
                }
            }

            pos += rec_len;
        }
    }

    return -1;
}

static int iso9660_resolve_path(FILE *bin_fp, uint32_t sector_size, uint32_t max_sectors,
                                uint32_t root_lba, uint32_t root_size, const char *rel_path,
                                uint32_t *out_lba, uint32_t *out_size) {
    char path_copy[128];
    snprintf(path_copy, sizeof(path_copy), "%s", rel_path);

    uint32_t cur_lba = root_lba;
    uint32_t cur_size = root_size;
    uint8_t flags = 0;

    char *p = path_copy;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;

        char *start = p;
        while (*p && *p != '/' && *p != '\\') p++;
        int has_more = (*p != '\0');
        if (has_more) {
            *p = '\0';
            p++;
        }

        uint32_t next_lba = 0;
        uint32_t next_size = 0;
        if (iso9660_find_in_dir(bin_fp, sector_size, max_sectors,
                                cur_lba, cur_size, start,
                                &next_lba, &next_size, &flags) != 0) {
            return -1;
        }

        cur_lba = next_lba;
        cur_size = next_size;

        if (has_more && !(flags & 0x02)) {
            return -2;
        }
    }

    *out_lba = cur_lba;
    *out_size = cur_size;
    return 0;
}

static void parse_system_cnf_text(const char *text, Ps1DiscImage *disc) {
    const char *p = text;
    char line[160];

    while (*p) {
        size_t len = 0;
        while (*p && *p != '\r' && *p != '\n' && len < sizeof(line) - 1) {
            line[len++] = *p++;
        }
        line[len] = '\0';
        while (*p == '\r' || *p == '\n') p++;

        char *s = line;
        while (*s && isspace((unsigned char)*s)) s++;

        if (strncasecmp(s, "BOOT", 4) == 0) {
            char *eq = strchr(s + 4, '=');
            if (!eq) continue;
            eq++;
            while (*eq && isspace((unsigned char)*eq)) eq++;

            if (strncasecmp(eq, "cdrom0:", 7) == 0) eq += 7;
            else if (strncasecmp(eq, "cdrom:", 6) == 0) eq += 6;

            while (*eq == '\\' || *eq == '/') eq++;

            size_t k = 0;
            while (eq[k] && eq[k] != ';' && !isspace((unsigned char)eq[k]) && k < sizeof(disc->boot_path) - 1) {
                disc->boot_path[k] = eq[k];
                k++;
            }
            disc->boot_path[k] = '\0';

            const char *base = disc->boot_path;
            const char *sl = strrchr(disc->boot_path, '\\');
            const char *fs = strrchr(disc->boot_path, '/');
            if (sl && (!fs || sl > fs)) base = sl + 1;
            else if (fs) base = fs + 1;

            if (base[0] != '\0') {
                snprintf(disc->game_id, sizeof(disc->game_id), "%s", base);
            }
        } else if (strncasecmp(s, "TCB", 3) == 0) {
            char *eq = strchr(s + 3, '=');
            if (eq) disc->cnf_tcb = (uint32_t)strtoul(eq + 1, NULL, 16);
        } else if (strncasecmp(s, "EVENT", 5) == 0) {
            char *eq = strchr(s + 5, '=');
            if (eq) disc->cnf_event = (uint32_t)strtoul(eq + 1, NULL, 16);
        } else if (strncasecmp(s, "STACK", 5) == 0) {
            char *eq = strchr(s + 5, '=');
            if (eq) disc->cnf_stack = (uint32_t)strtoul(eq + 1, NULL, 16);
        }
    }
}

static void detect_region(const uint8_t *exe_hdr, char *out_region, size_t max_len) {
    char marker[128];
    memcpy(marker, &exe_hdr[0x4C], sizeof(marker) - 1);
    marker[sizeof(marker) - 1] = '\0';

    if (strstr(marker, "North America") != NULL) {
        snprintf(out_region, max_len, "NTSC-U");
    } else if (strstr(marker, "Japan") != NULL) {
        snprintf(out_region, max_len, "NTSC-J");
    } else if (strstr(marker, "Europe") != NULL) {
        snprintf(out_region, max_len, "PAL");
    } else {
        snprintf(out_region, max_len, "DESC.");
    }
}

int ps1_inspect_disc(Ps1DiscImage *disc) {
    if (!disc || disc->bin_path[0] == '\0') return -1;

    FILE *bin_f = fopen(disc->bin_path, "rb");
    if (!bin_f) return -1;

    uint8_t sector[PS1_DATA_SIZE];
    int status = -2;

    if (disc->total_sectors > 16 &&
        ps1_read_data_sector(bin_f, 16, disc->sector_size, sector) == 0 &&
        sector[0] == 0x01 && memcmp(&sector[1], "CD001", 5) == 0) {

        uint32_t root_lba = read_le32(&sector[156 + 2]);
        uint32_t root_size = read_le32(&sector[156 + 10]);

        uint32_t cnf_lba = 0;
        uint32_t cnf_size = 0;
        if (iso9660_resolve_path(bin_f, disc->sector_size, disc->total_sectors,
                                 root_lba, root_size, "SYSTEM.CNF",
                                 &cnf_lba, &cnf_size) == 0) {
            if (cnf_lba < disc->total_sectors &&
                ps1_read_data_sector(bin_f, cnf_lba, disc->sector_size, sector) == 0) {
                size_t text_len = cnf_size;
                if (text_len >= PS1_DATA_SIZE) text_len = PS1_DATA_SIZE - 1;
                sector[text_len] = '\0';

                disc->cnf_found = 1;
                parse_system_cnf_text((const char *)sector, disc);
                status = 0;

                if (disc->boot_path[0] != '\0') {
                    uint32_t exe_lba = 0;
                    uint32_t exe_size = 0;
                    if (iso9660_resolve_path(bin_f, disc->sector_size, disc->total_sectors,
                                             root_lba, root_size, disc->boot_path,
                                             &exe_lba, &exe_size) == 0) {
                        disc->exe_file_lba = exe_lba;
                        disc->exe_file_size = exe_size;

                        uint8_t exe_hdr[PS1_DATA_SIZE];
                        if (exe_lba < disc->total_sectors &&
                            ps1_read_data_sector(bin_f, exe_lba, disc->sector_size, exe_hdr) == 0 &&
                            memcmp(exe_hdr, "PS-X EXE", 8) == 0) {
                            disc->exe_valid = 1;
                            disc->exe_pc = read_le32(&exe_hdr[0x10]);
                            disc->exe_gp = read_le32(&exe_hdr[0x14]);
                            disc->exe_load_addr = read_le32(&exe_hdr[0x18]);
                            disc->exe_text_size = read_le32(&exe_hdr[0x1C]);
                            disc->exe_sp_base = read_le32(&exe_hdr[0x30]);
                            disc->exe_sp_offset = read_le32(&exe_hdr[0x34]);
                            detect_region(exe_hdr, disc->region, sizeof(disc->region));
                        }
                    }
                }
            }
        }
    }

    fclose(bin_f);
    return status;
}
