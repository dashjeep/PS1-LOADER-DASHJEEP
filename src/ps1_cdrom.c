#include "ps1_cdrom.h"
#include "ps1_bus.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#define MAX_CD_FILES     16
#define MAX_CD_TRACKS    32
#define CACHE_SECTORS    16
#define IRQ_QUEUE_SIZE   16
#define FIFO_MAX         16

typedef struct {
    char path[512];
    uint32_t sector_size;
    uint32_t start_lba;
    uint32_t sector_count;
} CdFile;

typedef struct {
    int file_idx;
    uint32_t start_lba;
    uint32_t rel_offset_sectors;
    uint32_t is_audio;
    uint32_t sector_size;
} CdTrack;

typedef struct {
    uint8_t type;
    uint8_t resp[FIFO_MAX];
    int resp_len;
    int32_t delay;
    uint8_t set_sector_ready;
} CdIrqItem;

static CdFile cd_files[MAX_CD_FILES];
static int cd_file_count = 0;

static CdTrack cd_tracks[MAX_CD_TRACKS];
static int cd_track_count = 0;
static uint32_t total_sectors = 0;
static int disc_loaded = 0;

static FILE *cd_fp = NULL;
static int open_file_idx = -1;

static uint8_t cache_buf[CACHE_SECTORS * 2352] __attribute__((aligned(64)));
static int cache_file_idx = -1;
static uint32_t cache_start_sec = 0;
static uint32_t cache_count = 0;
static uint32_t cache_sec_size = 2352;

static uint8_t raw_sector_buf[2352] __attribute__((aligned(64)));
static uint8_t sector_ready_buf[2352] __attribute__((aligned(64)));
static uint32_t sector_ready_len = 0;
static int sector_ready_new = 0;

static uint8_t data_fifo[2352] __attribute__((aligned(64)));
static uint32_t data_idx = 0;
static uint32_t data_len = 0;

static uint8_t last_hdr[8];

static uint8_t reg_index = 0;
static uint8_t irq_enable = 0;
static uint8_t irq_flag = 0;
static uint8_t cd_stat = 0x10U;
static uint8_t cd_mode = 0x00U;
static uint8_t filter_file = 0;
static uint8_t filter_chan = 0;
static uint8_t bfrd = 0;
static uint8_t vol_ll = 0x80U, vol_lr = 0, vol_rl = 0, vol_rr = 0x80U;

static uint8_t param_fifo[FIFO_MAX];
static int param_len = 0;

static uint8_t resp_fifo[FIFO_MAX];
static int resp_idx = 0;
static int resp_len = 0;

static CdIrqItem irq_queue[IRQ_QUEUE_SIZE];
static int irq_head = 0;
static int irq_tail = 0;
static int irq_count = 0;

static uint32_t target_lba = 0;
static int has_target = 0;
static uint32_t current_lba = 0;
static int reading = 0;
static int playing_cdda = 0;
static int32_t read_timer = 0;

static uint32_t stat_read_count = 0;
static uint32_t stat_cmd_count = 0;
static uint8_t stat_last_cmd = 0;

static uint8_t bcd_to_dec(uint8_t v) {
    return (uint8_t)(((v >> 4) & 0x0FU) * 10U + (v & 0x0FU));
}

static uint8_t dec_to_bcd(uint32_t v) {
    if (v > 99U) v = 99U;
    return (uint8_t)(((v / 10U) << 4) | (v % 10U));
}

static void lba_to_msf_bcd(uint32_t lba, uint8_t *mm, uint8_t *ss, uint8_t *ff) {
    uint32_t f = lba % 75U;
    uint32_t total_sec = lba / 75U;
    uint32_t s = total_sec % 60U;
    uint32_t m = total_sec / 60U;
    *mm = dec_to_bcd(m);
    *ss = dec_to_bcd(s);
    *ff = dec_to_bcd(f);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void trim_line(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' ||
                       s[len - 1] == ' '  || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    char *start = s;
    while (*start == ' ' || *start == '\t') start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
}

static void clear_irq_queue(void) {
    irq_head = 0;
    irq_tail = 0;
    irq_count = 0;
}

static void queue_irq(uint8_t type, const uint8_t *resp, int rlen, int32_t delay, uint8_t is_sector) {
    if (irq_count >= IRQ_QUEUE_SIZE) return;
    CdIrqItem *it = &irq_queue[irq_tail];
    it->type = type;
    if (rlen > FIFO_MAX) rlen = FIFO_MAX;
    it->resp_len = rlen;
    if (rlen > 0 && resp) memcpy(it->resp, resp, (size_t)rlen);
    it->delay = delay;
    it->set_sector_ready = is_sector;
    irq_tail = (irq_tail + 1) % IRQ_QUEUE_SIZE;
    irq_count++;
}

static void queue_irq1_stat(uint8_t type, uint8_t s, int32_t delay) {
    queue_irq(type, &s, 1, delay, 0);
}

static void deliver_next_irq(void) {
    if (irq_count <= 0 || irq_flag != 0) return;

    CdIrqItem *it = &irq_queue[irq_head];
    irq_head = (irq_head + 1) % IRQ_QUEUE_SIZE;
    irq_count--;

    resp_idx = 0;
    resp_len = it->resp_len;
    if (resp_len > 0) memcpy(resp_fifo, it->resp, (size_t)resp_len);

    if (it->set_sector_ready) {
        sector_ready_new = 1;
        if (bfrd && data_idx >= data_len) {
            memcpy(data_fifo, sector_ready_buf, sector_ready_len);
            data_idx = 0;
            data_len = sector_ready_len;
            sector_ready_new = 0;
        }
    }

    irq_flag = it->type & 0x1FU;
    if (irq_flag & irq_enable) {
        ps1_bus_raise_irq(2U);
    }
}

static void load_data_fifo_from_ready(void) {
    if (sector_ready_len == 0) return;
    memcpy(data_fifo, sector_ready_buf, sector_ready_len);
    data_idx = 0;
    data_len = sector_ready_len;
    sector_ready_new = 0;
}

static int find_file_for_lba(uint32_t lba) {
    for (int i = 0; i < cd_file_count; i++) {
        if (lba >= cd_files[i].start_lba &&
            lba < cd_files[i].start_lba + cd_files[i].sector_count) {
            return i;
        }
    }
    return -1;
}

static int read_raw_sector(uint32_t lba, uint8_t *out_buf, uint32_t *out_sec_size) {
    if (!disc_loaded) return -1;

    int fi = find_file_for_lba(lba);
    if (fi < 0) {
        memset(out_buf, 0, 2352);
        if (out_sec_size) *out_sec_size = 2352;
        return -1;
    }

    CdFile *f = &cd_files[fi];
    uint32_t sec_sz = f->sector_size ? f->sector_size : 2352U;
    uint32_t file_sec = lba - f->start_lba;

    if (cache_file_idx != fi ||
        file_sec < cache_start_sec ||
        file_sec >= cache_start_sec + cache_count ||
        cache_sec_size != sec_sz) {
        if (open_file_idx != fi || !cd_fp) {
            if (cd_fp) {
                fclose(cd_fp);
                cd_fp = NULL;
            }
            cd_fp = fopen(f->path, "rb");
            if (!cd_fp) {
                open_file_idx = -1;
                return -2;
            }
            open_file_idx = fi;
        }

        uint32_t remain = f->sector_count - file_sec;
        uint32_t to_read = (remain > CACHE_SECTORS) ? CACHE_SECTORS : remain;
        long offset = (long)file_sec * (long)sec_sz;

        if (fseek(cd_fp, offset, SEEK_SET) != 0) {
            cache_count = 0;
            return -3;
        }

        size_t got = fread(cache_buf, sec_sz, to_read, cd_fp);
        if (got == 0) {
            cache_count = 0;
            return -4;
        }

        cache_file_idx = fi;
        cache_start_sec = file_sec;
        cache_count = (uint32_t)got;
        cache_sec_size = sec_sz;
    }

    uint32_t idx = file_sec - cache_start_sec;
    memcpy(out_buf, cache_buf + (idx * sec_sz), sec_sz);
    if (out_sec_size) *out_sec_size = sec_sz;
    return 0;
}

static int read_user_2048(uint32_t lba, uint8_t *out_2048) {
    uint32_t sec_sz = 2352U;
    int err = read_raw_sector(lba, raw_sector_buf, &sec_sz);
    if (err != 0) {
        memset(out_2048, 0, 2048);
        return err;
    }

    if (sec_sz == 2048U) {
        memcpy(out_2048, raw_sector_buf, 2048);
    } else if (raw_sector_buf[15] == 1U) {
        memcpy(out_2048, raw_sector_buf + 16, 2048);
    } else {
        memcpy(out_2048, raw_sector_buf + 24, 2048);
    }
    return 0;
}

static int fill_sector_ready(uint32_t lba) {
    uint32_t sec_sz = 2352U;
    int err = read_raw_sector(lba, raw_sector_buf, &sec_sz);
    if (err != 0) {
        memset(sector_ready_buf, 0, 2048);
        sector_ready_len = 2048;
        return err;
    }

    if (sec_sz == 2352U) {
        memcpy(last_hdr, raw_sector_buf + 12, 8);
        if (cd_mode & 0x20U) {
            memcpy(sector_ready_buf, raw_sector_buf + 12, 2340);
            sector_ready_len = 2340;
        } else if (raw_sector_buf[15] == 1U) {
            memcpy(sector_ready_buf, raw_sector_buf + 16, 2048);
            sector_ready_len = 2048;
        } else {
            memcpy(sector_ready_buf, raw_sector_buf + 24, 2048);
            sector_ready_len = 2048;
        }
    } else {
        uint8_t mm, ss, ff;
        lba_to_msf_bcd(lba + 150U, &mm, &ss, &ff);
        last_hdr[0] = mm;
        last_hdr[1] = ss;
        last_hdr[2] = ff;
        last_hdr[3] = 2U;
        last_hdr[4] = 0;
        last_hdr[5] = 0;
        last_hdr[6] = 0;
        last_hdr[7] = 0;
        memcpy(sector_ready_buf, raw_sector_buf, 2048);
        sector_ready_len = 2048;
    }
    return 0;
}

static uint32_t get_read_period_cycles(void) {
    return (cd_mode & 0x80U) ? 180000U : 360000U;
}

void ps1_cdrom_close(void) {
    if (cd_fp) {
        fclose(cd_fp);
        cd_fp = NULL;
    }
    open_file_idx = -1;
    cache_file_idx = -1;
    cache_count = 0;
    cd_file_count = 0;
    cd_track_count = 0;
    total_sectors = 0;
    disc_loaded = 0;
    reading = 0;
    playing_cdda = 0;
    cd_stat = 0x10U;
}

void ps1_cdrom_init(void) {
    ps1_cdrom_close();

    memset(cd_files, 0, sizeof(cd_files));
    memset(cd_tracks, 0, sizeof(cd_tracks));
    memset(last_hdr, 0, sizeof(last_hdr));
    memset(param_fifo, 0, sizeof(param_fifo));
    memset(resp_fifo, 0, sizeof(resp_fifo));
    memset(irq_queue, 0, sizeof(irq_queue));
    memset(sector_ready_buf, 0, sizeof(sector_ready_buf));
    memset(data_fifo, 0, sizeof(data_fifo));

    sector_ready_len = 0;
    sector_ready_new = 0;
    data_idx = 0;
    data_len = 0;

    reg_index = 0;
    irq_enable = 0;
    irq_flag = 0;
    cd_stat = 0x10U;
    cd_mode = 0;
    filter_file = 0;
    filter_chan = 0;
    bfrd = 0;
    vol_ll = 0x80U;
    vol_lr = 0;
    vol_rl = 0;
    vol_rr = 0x80U;

    param_len = 0;
    resp_idx = 0;
    resp_len = 0;
    clear_irq_queue();

    target_lba = 0;
    has_target = 0;
    current_lba = 0;
    reading = 0;
    playing_cdda = 0;
    read_timer = 0;

    stat_read_count = 0;
    stat_cmd_count = 0;
    stat_last_cmd = 0;
}

static void extract_dir(const char *path, char *dir_out, size_t max_len) {
    const char *slash = strrchr(path, '/');
    if (!slash) {
        if (max_len > 0) dir_out[0] = '\0';
        return;
    }
    size_t len = (size_t)(slash - path + 1);
    if (len >= max_len) len = max_len - 1;
    memcpy(dir_out, path, len);
    dir_out[len] = '\0';
}

int ps1_cdrom_open_cue(const char *cue_path) {
    ps1_cdrom_close();
    if (!cue_path || !cue_path[0]) return -1;

    FILE *fp = fopen(cue_path, "r");
    if (!fp) return -2;

    char base_dir[512];
    extract_dir(cue_path, base_dir, sizeof(base_dir));

    char line[768];
    int cur_file = -1;
    int cur_track = -1;

    while (fgets(line, sizeof(line), fp) != NULL) {
        trim_line(line);
        if (line[0] == '\0') continue;

        if (strncasecmp(line, "FILE ", 5) == 0) {
            if (cd_file_count >= MAX_CD_FILES) continue;
            char fname[512];
            fname[0] = '\0';

            const char *p = line + 5;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '"') {
                p++;
                const char *q = strchr(p, '"');
                if (q) {
                    size_t n = (size_t)(q - p);
                    if (n >= sizeof(fname)) n = sizeof(fname) - 1;
                    memcpy(fname, p, n);
                    fname[n] = '\0';
                }
            } else {
                const char *q = p;
                while (*q && *q != ' ' && *q != '\t') q++;
                size_t n = (size_t)(q - p);
                if (n >= sizeof(fname)) n = sizeof(fname) - 1;
                memcpy(fname, p, n);
                fname[n] = '\0';
            }

            if (fname[0] != '\0') {
                cur_file = cd_file_count++;
                CdFile *cf = &cd_files[cur_file];
                size_t dlen = strlen(base_dir);
                size_t flen = strlen(fname);
                if (dlen + flen >= sizeof(cf->path)) {
                    fclose(fp);
                    ps1_cdrom_close();
                    return -3;
                }
                memcpy(cf->path, base_dir, dlen);
                memcpy(cf->path + dlen, fname, flen + 1);
                cf->sector_size = 2352U;
                cf->start_lba = 0;
                cf->sector_count = 0;
            }
        } else if (strncasecmp(line, "TRACK ", 6) == 0) {
            if (cur_file < 0 || cd_track_count >= MAX_CD_TRACKS) continue;
            int trk_num = 0;
            char mode_str[64];
            mode_str[0] = '\0';
            if (sscanf(line + 6, "%d %63s", &trk_num, mode_str) >= 2) {
                cur_track = cd_track_count++;
                CdTrack *tr = &cd_tracks[cur_track];
                tr->file_idx = cur_file;
                tr->start_lba = 0;
                tr->rel_offset_sectors = 0;
                if (strcasecmp(mode_str, "AUDIO") == 0) {
                    tr->is_audio = 1;
                    tr->sector_size = 2352U;
                } else if (strstr(mode_str, "2048") != NULL) {
                    tr->is_audio = 0;
                    tr->sector_size = 2048U;
                } else {
                    tr->is_audio = 0;
                    tr->sector_size = 2352U;
                }
                if (cd_files[cur_file].sector_count == 0 && !tr->is_audio) {
                    cd_files[cur_file].sector_size = tr->sector_size;
                }
            }
        } else if (strncasecmp(line, "INDEX 01 ", 9) == 0) {
            if (cur_track < 0) continue;
            int mm = 0, ss = 0, ff = 0;
            if (sscanf(line + 9, "%d:%d:%d", &mm, &ss, &ff) == 3) {
                cd_tracks[cur_track].rel_offset_sectors =
                    (uint32_t)(mm * 60 + ss) * 75U + (uint32_t)ff;
            }
        }
    }

    fclose(fp);

    if (cd_file_count == 0 || cd_track_count == 0) {
        ps1_cdrom_close();
        return -4;
    }

    uint32_t running_lba = 0;
    for (int i = 0; i < cd_file_count; i++) {
        FILE *bf = fopen(cd_files[i].path, "rb");
        if (!bf) {
            ps1_cdrom_close();
            return -5;
        }
        fseek(bf, 0, SEEK_END);
        long sz = ftell(bf);
        fclose(bf);
        if (sz <= 0) {
            ps1_cdrom_close();
            return -6;
        }
        cd_files[i].start_lba = running_lba;
        cd_files[i].sector_count = (uint32_t)sz / cd_files[i].sector_size;
        running_lba += cd_files[i].sector_count;
    }

    total_sectors = running_lba;

    for (int i = 0; i < cd_track_count; i++) {
        int fi = cd_tracks[i].file_idx;
        cd_tracks[i].start_lba = cd_files[fi].start_lba + cd_tracks[i].rel_offset_sectors;
    }

    disc_loaded = 1;
    cd_stat = 0x02U;
    current_lba = 0;
    target_lba = 0;
    has_target = 0;
    reading = 0;
    playing_cdda = 0;
    return 0;
}

int ps1_cdrom_load_psx_exe(uint32_t exe_lba, uint8_t *ps1_ram, uint32_t ram_size,
                           uint32_t *out_pc, uint32_t *out_gp, uint32_t *out_sp) {
    if (!disc_loaded || !ps1_ram || ram_size == 0) return -1;

    uint8_t hdr[2048];
    if (read_user_2048(exe_lba, hdr) != 0) return -2;
    if (memcmp(hdr, "PS-X EXE", 8) != 0) return -3;

    uint32_t init_pc   = read_le32(hdr + 0x10);
    uint32_t init_gp   = read_le32(hdr + 0x14);
    uint32_t dest_addr = read_le32(hdr + 0x18);
    uint32_t text_size = read_le32(hdr + 0x1C);
    uint32_t bss_addr  = read_le32(hdr + 0x28);
    uint32_t bss_size  = read_le32(hdr + 0x2C);
    uint32_t sp_base   = read_le32(hdr + 0x30);
    uint32_t sp_offset = read_le32(hdr + 0x34);

    uint32_t dest_off = dest_addr & 0x001FFFFFU;
    if (dest_off >= ram_size) return -4;

    uint32_t sec_count = (text_size + 2047U) / 2048U;
    uint8_t sec_buf[2048];

    for (uint32_t i = 0; i < sec_count; i++) {
        if (read_user_2048(exe_lba + 1U + i, sec_buf) != 0) return -5;
        uint32_t dst_pos = dest_off + (i * 2048U);
        if (dst_pos >= ram_size) break;
        uint32_t copy_len = 2048U;
        if (dst_pos + copy_len > ram_size) copy_len = ram_size - dst_pos;
        memcpy(ps1_ram + dst_pos, sec_buf, copy_len);
    }

    if (bss_size > 0 && bss_addr != 0) {
        uint32_t bss_off = bss_addr & 0x001FFFFFU;
        if (bss_off < ram_size) {
            uint32_t clear_len = bss_size;
            if (bss_off + clear_len > ram_size) clear_len = ram_size - bss_off;
            memset(ps1_ram + bss_off, 0, clear_len);
        }
    }

    if (out_pc) *out_pc = init_pc;
    if (out_gp) *out_gp = init_gp;
    if (out_sp) *out_sp = (sp_base != 0U) ? (sp_base + sp_offset) : 0x801FFFF0U;
    return 0;
}

static void execute_cd_cmd(uint8_t cmd) {
    uint8_t p[FIFO_MAX];
    int plen = param_len;
    if (plen > 0) memcpy(p, param_fifo, (size_t)plen);
    param_len = 0;

    stat_cmd_count++;
    stat_last_cmd = cmd;
    clear_irq_queue();

    uint8_t r[FIFO_MAX];

    switch (cmd) {
        case 0x01U: /* Getstat */
            queue_irq1_stat(3U, cd_stat, 4000);
            break;

        case 0x02U: { /* Setloc */
            if (plen >= 3) {
                uint32_t mm = bcd_to_dec(p[0]);
                uint32_t ss = bcd_to_dec(p[1]);
                uint32_t ff = bcd_to_dec(p[2]);
                int32_t lba = (int32_t)((mm * 60U + ss) * 75U + ff) - 150;
                if (lba < 0) lba = 0;
                target_lba = (uint32_t)lba;
                has_target = 1;
            }
            queue_irq1_stat(3U, cd_stat, 4000);
            break;
        }

        case 0x03U: /* Play */
            if (has_target) {
                current_lba = target_lba;
                has_target = 0;
            }
            reading = 0;
            playing_cdda = 1;
            cd_stat = (uint8_t)((cd_stat & ~0x60U) | 0x82U);
            queue_irq1_stat(3U, cd_stat, 4000);
            break;

        case 0x06U: /* ReadN */
        case 0x1BU: /* ReadS */
            if (has_target) {
                current_lba = target_lba;
                has_target = 0;
            }
            playing_cdda = 0;
            reading = 1;
            cd_stat = (uint8_t)((cd_stat & ~0xC0U) | 0x22U);
            read_timer = (int32_t)get_read_period_cycles() / 2;
            queue_irq1_stat(3U, cd_stat, 4000);
            break;

        case 0x07U: /* MotorOn */
            cd_stat |= 0x02U;
            queue_irq1_stat(3U, cd_stat, 4000);
            queue_irq1_stat(2U, cd_stat, 16000);
            break;

        case 0x08U: /* Stop */
            reading = 0;
            playing_cdda = 0;
            queue_irq1_stat(3U, cd_stat, 4000);
            cd_stat &= (uint8_t)~0xE2U;
            queue_irq1_stat(2U, cd_stat, 16000);
            break;

        case 0x09U: /* Pause */
            queue_irq1_stat(3U, cd_stat, 4000);
            reading = 0;
            playing_cdda = 0;
            cd_stat = (uint8_t)((cd_stat & ~0xE0U) | 0x02U);
            queue_irq1_stat(2U, cd_stat, 12000);
            break;

        case 0x0AU: /* Init */
            cd_mode = 0;
            reading = 0;
            playing_cdda = 0;
            filter_file = 0;
            filter_chan = 0;
            cd_stat = disc_loaded ? 0x02U : 0x10U;
            queue_irq1_stat(3U, cd_stat, 4000);
            queue_irq1_stat(2U, cd_stat, 16000);
            break;

        case 0x0BU: /* Mute */
        case 0x0CU: /* Demute */
            queue_irq1_stat(3U, cd_stat, 4000);
            break;

        case 0x0DU: /* Setfilter */
            if (plen >= 2) {
                filter_file = p[0];
                filter_chan = p[1];
            }
            queue_irq1_stat(3U, cd_stat, 4000);
            break;

        case 0x0EU: /* Setmode */
            if (plen >= 1) cd_mode = p[0];
            queue_irq1_stat(3U, cd_stat, 4000);
            break;

        case 0x0FU: /* Getparam */
            r[0] = cd_stat;
            r[1] = cd_mode;
            r[2] = 0;
            r[3] = filter_file;
            r[4] = filter_chan;
            queue_irq(3U, r, 5, 4000, 0);
            break;

        case 0x10U: /* GetlocL */
            queue_irq(3U, last_hdr, 8, 4000, 0);
            break;

        case 0x11U: { /* GetlocP */
            int t_idx = 0;
            for (int i = 0; i < cd_track_count; i++) {
                if (current_lba >= cd_tracks[i].start_lba) t_idx = i;
            }
            uint32_t rel = (cd_track_count > 0 && current_lba >= cd_tracks[t_idx].start_lba)
                         ? (current_lba - cd_tracks[t_idx].start_lba) : 0;
            uint8_t rmm, rss, rff, amm, ass, aff;
            lba_to_msf_bcd(rel, &rmm, &rss, &rff);
            lba_to_msf_bcd(current_lba + 150U, &amm, &ass, &aff);
            r[0] = dec_to_bcd((uint32_t)(t_idx + 1));
            r[1] = 0x01U;
            r[2] = rmm;
            r[3] = rss;
            r[4] = rff;
            r[5] = amm;
            r[6] = ass;
            r[7] = aff;
            queue_irq(3U, r, 8, 4000, 0);
            break;
        }

        case 0x12U: /* SetSession */
            queue_irq1_stat(3U, cd_stat, 4000);
            queue_irq1_stat(2U, cd_stat, 12000);
            break;

        case 0x13U: /* GetTN */
            r[0] = cd_stat;
            r[1] = 0x01U;
            r[2] = dec_to_bcd((uint32_t)(cd_track_count > 0 ? cd_track_count : 1));
            queue_irq(3U, r, 3, 4000, 0);
            break;

        case 0x14U: { /* GetTD */
            uint32_t trk = (plen >= 1) ? bcd_to_dec(p[0]) : 0;
            uint32_t lba = total_sectors + 150U;
            if (trk >= 1U && trk <= (uint32_t)cd_track_count) {
                lba = cd_tracks[trk - 1U].start_lba + 150U;
            }
            uint8_t mm, ss, ff;
            lba_to_msf_bcd(lba, &mm, &ss, &ff);
            r[0] = cd_stat;
            r[1] = mm;
            r[2] = ss;
            queue_irq(3U, r, 3, 4000, 0);
            break;
        }

        case 0x15U: /* SeekL */
        case 0x16U: /* SeekP */
            if (has_target) {
                current_lba = target_lba;
                has_target = 0;
            }
            reading = 0;
            playing_cdda = 0;
            queue_irq1_stat(3U, (uint8_t)(cd_stat | 0x40U), 4000);
            cd_stat = (uint8_t)((cd_stat & ~0xE0U) | 0x02U);
            queue_irq1_stat(2U, cd_stat, 16000);
            break;

        case 0x19U: /* Test */
            if (plen >= 1 && p[0] == 0x20U) {
                r[0] = 0x95U;
                r[1] = 0x05U;
                r[2] = 0x16U;
                r[3] = 0xC1U;
                queue_irq(3U, r, 4, 4000, 0);
            } else {
                r[0] = 0x00U;
                queue_irq(3U, r, 1, 4000, 0);
            }
            break;

        case 0x1AU: /* GetID */
            queue_irq1_stat(3U, cd_stat, 4000);
            if (disc_loaded) {
                r[0] = 0x02U;
                r[1] = 0x00U;
                r[2] = 0x20U;
                r[3] = 0x00U;
                r[4] = 'S';
                r[5] = 'C';
                r[6] = 'E';
                r[7] = 'A';
                queue_irq(2U, r, 8, 18000, 0);
            } else {
                r[0] = 0x11U;
                r[1] = 0x80U;
                queue_irq(5U, r, 2, 18000, 0);
            }
            break;

        case 0x1CU: /* Reset */
        case 0x1EU: /* ReadTOC */
            queue_irq1_stat(3U, cd_stat, 4000);
            if (cmd == 0x1EU) queue_irq1_stat(2U, cd_stat, 16000);
            break;

        default:
            queue_irq1_stat(3U, cd_stat, 4000);
            break;
    }
}

void ps1_cdrom_tick(uint32_t cycles) {
    if (irq_count > 0 && irq_flag == 0) {
        irq_queue[irq_head].delay -= (int32_t)cycles;
        if (irq_queue[irq_head].delay <= 0) {
            deliver_next_irq();
        }
        return;
    }

    if (reading && disc_loaded && irq_count == 0 && irq_flag == 0) {
        read_timer -= (int32_t)cycles;
        if (read_timer <= 0) {
            read_timer = (int32_t)get_read_period_cycles();
            if (current_lba >= total_sectors) {
                reading = 0;
                cd_stat &= (uint8_t)~0x20U;
                return;
            }

            if (fill_sector_ready(current_lba) == 0) {
                stat_read_count++;
            }
            current_lba++;

            if ((cd_mode & 0x40U) && (cd_mode & 0x08U) &&
                last_hdr[3] == 2U && (last_hdr[6] & 0x04U) && !(last_hdr[6] & 0x08U)) {
                return;
            }

            queue_irq(1U, &cd_stat, 1, 0, 1);
            deliver_next_irq();
        }
    } else if (playing_cdda && disc_loaded) {
        read_timer -= (int32_t)cycles;
        if (read_timer <= 0) {
            read_timer = 360000;
            if (current_lba < total_sectors) current_lba++;
            else playing_cdda = 0;
        }
    }
}

uint8_t ps1_cdrom_read8(uint32_t addr) {
    uint32_t reg = addr & 3U;

    if (reg == 0U) {
        uint8_t st = reg_index & 3U;
        if (param_len == 0) st |= 0x08U;
        if (param_len < FIFO_MAX) st |= 0x10U;
        if (resp_idx < resp_len) st |= 0x20U;
        if (data_idx < data_len) st |= 0x40U;
        return st;
    }

    if (reg == 1U) {
        if (resp_idx < resp_len) return resp_fifo[resp_idx++];
        return 0;
    }

    if (reg == 2U) {
        if (data_idx < data_len) return data_fifo[data_idx++];
        return 0;
    }

    if (reg_index == 0U || reg_index == 2U) {
        return (uint8_t)(0xE0U | (irq_enable & 0x1FU));
    }
    return (uint8_t)(0xE0U | (irq_flag & 0x1FU));
}

void ps1_cdrom_write8(uint32_t addr, uint8_t val) {
    uint32_t reg = addr & 3U;

    if (reg == 0U) {
        reg_index = val & 3U;
        return;
    }

    if (reg == 1U) {
        if (reg_index == 0U) {
            execute_cd_cmd(val);
        } else if (reg_index == 3U) {
            vol_rr = val;
        }
        return;
    }

    if (reg == 2U) {
        if (reg_index == 0U) {
            if (param_len < FIFO_MAX) param_fifo[param_len++] = val;
        } else if (reg_index == 1U) {
            irq_enable = val & 0x1FU;
            if (irq_flag & irq_enable) {
                ps1_bus_raise_irq(2U);
            }
        } else if (reg_index == 2U) {
            vol_ll = val;
        } else {
            vol_rl = val;
        }
        return;
    }

    if (reg_index == 0U) {
        if (val & 0x80U) {
            if (!bfrd || sector_ready_new || data_idx >= data_len) {
                load_data_fifo_from_ready();
            }
            bfrd = 1;
        } else {
            bfrd = 0;
            data_idx = 0;
            data_len = 0;
        }
    } else if (reg_index == 1U) {
        irq_flag &= (uint8_t)~(val & 0x1FU);
        if (val & 0x40U) {
            param_len = 0;
        }
    } else if (reg_index == 2U) {
        vol_lr = val;
    } else {
        (void)vol_ll; (void)vol_lr; (void)vol_rl; (void)vol_rr;
    }
}

uint32_t ps1_cdrom_read_data_word(void) {
    uint32_t b0 = (data_idx < data_len) ? data_fifo[data_idx++] : 0U;
    uint32_t b1 = (data_idx < data_len) ? data_fifo[data_idx++] : 0U;
    uint32_t b2 = (data_idx < data_len) ? data_fifo[data_idx++] : 0U;
    uint32_t b3 = (data_idx < data_len) ? data_fifo[data_idx++] : 0U;
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

uint32_t ps1_cdrom_get_read_count(void) { return stat_read_count; }
uint32_t ps1_cdrom_get_cmd_count(void)  { return stat_cmd_count; }
uint8_t  ps1_cdrom_get_last_cmd(void)   { return stat_last_cmd; }
