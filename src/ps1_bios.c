#include "ps1_bios.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static uint8_t ps1_bios_rom[PS1_BIOS_SIZE] __attribute__((aligned(64)));

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static uint32_t crc32_compute(const uint8_t *data, size_t len) {
    static uint32_t table[256];
    static int table_init = 0;

    if (!table_init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int j = 0; j < 8; j++) {
                if (c & 1U) c = 0xEDB88320U ^ (c >> 1);
                else c >>= 1;
            }
            table[i] = c;
        }
        table_init = 1;
    }

    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFU;
}

static const uint8_t *find_ascii_bytes(const uint8_t *haystack, size_t hlen, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0 || nlen > hlen) return NULL;

    size_t limit = hlen - nlen;
    for (size_t i = 0; i <= limit; i++) {
        if (haystack[i] == (uint8_t)needle[0] && memcmp(haystack + i, needle, nlen) == 0) {
            return haystack + i;
        }
    }
    return NULL;
}

static int join_path(const char *dir, const char *name, char *out, size_t max_len) {
    size_t len = strlen(dir);
    int written;
    if (len > 0 && dir[len - 1] == '/') {
        written = snprintf(out, max_len, "%s%s", dir, name);
    } else {
        written = snprintf(out, max_len, "%s/%s", dir, name);
    }
    return (written > 0 && (size_t)written < max_len) ? 0 : -1;
}

static int has_bin_extension(const char *name) {
    size_t len = strlen(name);
    return (len > 4 && strcasecmp(name + len - 4, ".bin") == 0);
}

static int is_named_bios_candidate(const char *name) {
    if (!has_bin_extension(name)) return 0;

    if (strcasecmp(name, "bios.bin") == 0) return 1;
    if (strcasecmp(name, "ps1_bios.bin") == 0) return 1;
    if (strcasecmp(name, "psx_bios.bin") == 0) return 1;
    if (strncasecmp(name, "scph", 4) == 0) return 1;
    if (strncasecmp(name, "psxonpsp", 8) == 0) return 1;
    if (strncasecmp(name, "openbios", 8) == 0) return 1;

    return 0;
}

static int is_cd_sync_header(const uint8_t *buf) {
    static const uint8_t cd_sync[12] = {
        0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00
    };
    return (memcmp(buf, cd_sync, sizeof(cd_sync)) == 0);
}

static int is_blank_buffer(const uint8_t *buf, size_t len) {
    uint8_t first = buf[0];
    if (first != 0x00 && first != 0xFF) return 0;

    for (size_t i = 1; i < len; i++) {
        if (buf[i] != first) return 0;
    }
    return 1;
}

static void detect_bios_metadata(const uint8_t *rom, Ps1BiosInfo *info) {
    snprintf(info->version, sizeof(info->version), "DESCONHECIDA");
    snprintf(info->region, sizeof(info->region), "DESC.");

    // Busca todas as ocorrencias de "System ROM Version" e prefere a que traz regiao (A/E/J)
    const char *needle = "System ROM Version";
    size_t nlen = strlen(needle);
    size_t offset = 0;
    char best_ver[64] = "";
    char best_reg[16] = "DESC.";

    while (offset + nlen <= PS1_BIOS_SIZE) {
        const uint8_t *ver = find_ascii_bytes(rom + offset, PS1_BIOS_SIZE - offset, needle);
        if (!ver) break;

        size_t pos = (size_t)(ver - rom);
        size_t max_avail = PS1_BIOS_SIZE - pos;
        if (max_avail >= sizeof(best_ver)) max_avail = sizeof(best_ver) - 1;

        char cand[64];
        size_t k = 0;
        while (k < max_avail && ver[k] >= 0x20 && ver[k] <= 0x7E) {
            cand[k] = (char)ver[k];
            k++;
        }
        cand[k] = '\0';

        while (k > 0 && isspace((unsigned char)cand[k - 1])) {
            cand[--k] = '\0';
        }

        char cand_reg[16] = "DESC.";
        if (k >= 2 && cand[k - 2] == ' ') {
            char reg = (char)toupper((unsigned char)cand[k - 1]);
            if (reg == 'A') snprintf(cand_reg, sizeof(cand_reg), "NTSC-U");
            else if (reg == 'E') snprintf(cand_reg, sizeof(cand_reg), "PAL");
            else if (reg == 'J') snprintf(cand_reg, sizeof(cand_reg), "NTSC-J");
        }

        if (best_ver[0] == '\0' ||
            (strcmp(best_reg, "DESC.") == 0 && strcmp(cand_reg, "DESC.") != 0) ||
            (strcmp(cand_reg, "DESC.") != 0 && strlen(cand) > strlen(best_ver))) {
            snprintf(best_ver, sizeof(best_ver), "%s", cand);
            snprintf(best_reg, sizeof(best_reg), "%s", cand_reg);
        }

        offset = pos + nlen;
    }

    if (best_ver[0] != '\0') {
        snprintf(info->version, sizeof(info->version), "%s", best_ver);
        snprintf(info->region, sizeof(info->region), "%s", best_reg);
    }

    // Identificacao por CRC32 conhecido para complementar versao/regiao
    if (info->crc32 == 0x37157331U) {
        snprintf(info->version, sizeof(info->version), "SCPH-1001 (v2.2 12/04/95 A)");
        snprintf(info->region, sizeof(info->region), "NTSC-U");
        return;
    } else if (info->crc32 == 0x8D8CB7E4U) {
        snprintf(info->version, sizeof(info->version), "SCPH-5501 (v3.0 11/18/96 A)");
        snprintf(info->region, sizeof(info->region), "NTSC-U");
        return;
    } else if (info->crc32 == 0x1E68C231U) {
        snprintf(info->version, sizeof(info->version), "SCPH-7001/9001 (v4.1 A)");
        snprintf(info->region, sizeof(info->region), "NTSC-U");
        return;
    } else if (info->crc32 == 0xD786F0B9U) {
        snprintf(info->version, sizeof(info->version), "SCPH-1002 (v2.0 E)");
        snprintf(info->region, sizeof(info->region), "PAL");
        return;
    } else if (info->crc32 == 0x3B601FC8U) {
        snprintf(info->version, sizeof(info->version), "SCPH-1000 (v1.0 J)");
        snprintf(info->region, sizeof(info->region), "NTSC-J");
        return;
    }

    if (best_ver[0] != '\0') return;

    if (find_ascii_bytes(rom, PS1_BIOS_SIZE, "OpenBIOS") != NULL) {
        snprintf(info->version, sizeof(info->version), "OpenBIOS");
        snprintf(info->region, sizeof(info->region), "LIVRE");
        return;
    }

    if (find_ascii_bytes(rom, PS1_BIOS_SIZE, "Sony Computer Entertainment") != NULL) {
        snprintf(info->version, sizeof(info->version), "Sony PS1 ROM");
    }

    if (find_ascii_bytes(rom, PS1_BIOS_SIZE, "North America") != NULL) {
        snprintf(info->region, sizeof(info->region), "NTSC-U");
    } else if (find_ascii_bytes(rom, PS1_BIOS_SIZE, "Europe") != NULL) {
        snprintf(info->region, sizeof(info->region), "PAL");
    } else if (find_ascii_bytes(rom, PS1_BIOS_SIZE, "Japan") != NULL) {
        snprintf(info->region, sizeof(info->region), "NTSC-J");
    }
}

void ps1_bios_init(Ps1BiosInfo *info) {
    if (!info) return;
    memset(info, 0, sizeof(Ps1BiosInfo));
    snprintf(info->filename, sizeof(info->filename), "Nao encontrada");
    snprintf(info->version, sizeof(info->version), "N/D");
    snprintf(info->region, sizeof(info->region), "N/D");
}

static int try_load_bios_file(const char *full_path, const char *filename,
                              Ps1BiosInfo *out_info, Ps1BiosInfo *invalid_fallback) {
    FILE *f = fopen(full_path, "rb");
    if (!f) return 0;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 0;
    }

    long sz = ftell(f);
    if (sz != (long)PS1_BIOS_SIZE) {
        fclose(f);
        if (invalid_fallback && !invalid_fallback->found) {
            ps1_bios_init(invalid_fallback);
            invalid_fallback->found = 1;
            invalid_fallback->valid = 0;
            invalid_fallback->loaded = 0;
            invalid_fallback->file_size = (sz > 0) ? (uint32_t)sz : 0U;
            snprintf(invalid_fallback->path, sizeof(invalid_fallback->path), "%s", full_path);
            snprintf(invalid_fallback->filename, sizeof(invalid_fallback->filename), "%s", filename);
        }
        return 0;
    }

    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 0;
    }

    size_t total_read = 0;
    while (total_read < PS1_BIOS_SIZE) {
        size_t to_read = PS1_BIOS_SIZE - total_read;
        if (to_read > 16384U) to_read = 16384U;
        size_t n = fread(ps1_bios_rom + total_read, 1, to_read, f);
        if (n == 0) break;
        total_read += n;
    }
    fclose(f);

    if (total_read != PS1_BIOS_SIZE ||
        is_cd_sync_header(ps1_bios_rom) ||
        is_blank_buffer(ps1_bios_rom, 256)) {
        memset(ps1_bios_rom, 0, PS1_BIOS_SIZE);
        if (invalid_fallback && !invalid_fallback->found) {
            ps1_bios_init(invalid_fallback);
            invalid_fallback->found = 1;
            invalid_fallback->valid = 0;
            invalid_fallback->loaded = 0;
            invalid_fallback->file_size = (uint32_t)total_read;
            snprintf(invalid_fallback->path, sizeof(invalid_fallback->path), "%s", full_path);
            snprintf(invalid_fallback->filename, sizeof(invalid_fallback->filename), "%s", filename);
        }
        return 0;
    }

    ps1_bios_init(out_info);
    out_info->found = 1;
    out_info->valid = 1;
    out_info->loaded = 1;
    out_info->file_size = PS1_BIOS_SIZE;
    out_info->crc32 = crc32_compute(ps1_bios_rom, PS1_BIOS_SIZE);
    out_info->entry_word = read_le32(ps1_bios_rom);
    snprintf(out_info->path, sizeof(out_info->path), "%s", full_path);
    snprintf(out_info->filename, sizeof(out_info->filename), "%s", filename);
    detect_bios_metadata(ps1_bios_rom, out_info);

    return 1;
}

static int scan_dir_for_bios(const char *dir_path, int allow_any_512k_bin,
                             Ps1BiosInfo *out_info, Ps1BiosInfo *invalid_fallback) {
    DIR *d = opendir(dir_path);
    if (!d) return 0;

    struct dirent *dir;
    while ((dir = readdir(d)) != NULL) {
        if (dir->d_name[0] == '.') continue;
        if (!has_bin_extension(dir->d_name)) continue;

        char full_path[512];
        if (join_path(dir_path, dir->d_name, full_path, sizeof(full_path)) != 0) {
            continue;
        }

        if (is_named_bios_candidate(dir->d_name)) {
            if (try_load_bios_file(full_path, dir->d_name, out_info, invalid_fallback)) {
                closedir(d);
                return 1;
            }
        } else if (allow_any_512k_bin) {
            struct stat st;
            if (stat(full_path, &st) == 0 &&
                !S_ISDIR(st.st_mode) &&
                st.st_size == (off_t)PS1_BIOS_SIZE) {
                if (try_load_bios_file(full_path, dir->d_name, out_info, invalid_fallback)) {
                    closedir(d);
                    return 1;
                }
            }
        }
    }

    closedir(d);
    return 0;
}

int ps1_bios_auto_load(Ps1BiosInfo *info) {
    static const char *search_dirs[] = {
        "mass0:/PS1",
        "mass0:/PS1/BIOS",
        "mass1:/PS1",
        "mass1:/PS1/BIOS"
    };
    const int num_dirs = (int)(sizeof(search_dirs) / sizeof(search_dirs[0]));

    if (!info) return -1;

    ps1_bios_init(info);
    memset(ps1_bios_rom, 0, PS1_BIOS_SIZE);

    Ps1BiosInfo invalid_fallback;
    ps1_bios_init(&invalid_fallback);

    for (int i = 0; i < num_dirs; i++) {
        if (scan_dir_for_bios(search_dirs[i], 0, info, &invalid_fallback)) {
            return 0;
        }
    }

    for (int i = 0; i < num_dirs; i++) {
        if (scan_dir_for_bios(search_dirs[i], 1, info, &invalid_fallback)) {
            return 0;
        }
    }

    if (invalid_fallback.found) {
        *info = invalid_fallback;
        return -2;
    }

    return -1;
}

const uint8_t *ps1_bios_get_rom(void) {
    return ps1_bios_rom;
}
