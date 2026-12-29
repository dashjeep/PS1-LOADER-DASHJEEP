#include <tamtypes.h>
#include <kernel.h>
#include <sifrpc.h>
#include <iopcontrol.h>
#include <iopheap.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <gsKit.h>
#include <dmaKit.h>
#include <gsToolkit.h>
#include <libpad.h>
#include "cue_bin.h"
#include "ps1_bios.h"
#include "ps1_gpu.h"
#include "ps1_cdrom.h"
#include "ps1_pad.h"
#include "ps1_bus.h"
#include "ps1_cpu.h"

#define MAX_GAMES       64
#define VISIBLE_GAMES   7
#define VIEW_BROWSER    0
#define VIEW_INSPECTOR  1
#define VIEW_BIOS       2
#define VIEW_EMU        3

extern unsigned char sio2man_irx[];
extern unsigned int size_sio2man_irx;
extern unsigned char padman_irx[];
extern unsigned int size_padman_irx;
extern unsigned char iomanX_irx[];
extern unsigned int size_iomanX_irx;
extern unsigned char bdm_irx[];
extern unsigned int size_bdm_irx;
extern unsigned char bdmfs_fatfs_irx[];
extern unsigned int size_bdmfs_fatfs_irx;
extern unsigned char mx4sio_bd_irx[];
extern unsigned int size_mx4sio_bd_irx;

static char padBuf[256] __attribute__((aligned(64)));
static Ps1DiscImage games[MAX_GAMES];
static char game_cue_paths[MAX_GAMES][512];
static Ps1BiosInfo bios_info;
static Ps1Cpu ps1_cpu;
static uint16_t emu_fb[256 * 512] __attribute__((aligned(64)));
static GSTEXTURE emu_tex;

static const uint32_t speed_steps[3] = { 180000U, 360000U, 560000U };
static const char *speed_labels[3]   = { "1X", "2X", "MAX" };

static int game_count = 0;
static int selected = 0;
static int scroll_offset = 0;
static int view_mode = VIEW_BROWSER;
static int mass_mounted = 0;
static int ignored_cues = 0;
static int emu_show_hud = 1;
static int emu_speed_idx = 0;
static int emu_game_mode = 0;
static uint32_t emu_vblanks = 0;
static char active_source[64] = "NENHUMA";
static char mx4_status[48] = "PENDENTE";
static char last_cue_error[96] = "";
static char notice_msg[96] = "";
static int notice_frames = 0;

static void draw_rect(GSGLOBAL *gsGlobal, float x1, float y1, float x2, float y2, int z, u64 color) {
    u8 prev_alpha = gsGlobal->PrimAlphaEnable;
    gsGlobal->PrimAlphaEnable = GS_SETTING_OFF;
    gsKit_prim_quad(gsGlobal,
                    x1, y1,
                    x2, y1,
                    x1, y2,
                    x2, y2,
                    z, color);
    gsGlobal->PrimAlphaEnable = prev_alpha;
}

static void clear_screen(GSGLOBAL *gsGlobal, u64 color) {
    gsKit_set_test(gsGlobal, GS_ZTEST_OFF);
    draw_rect(gsGlobal, 0.0f, 0.0f, (float)gsGlobal->Width, (float)gsGlobal->Height, 0, color);
}

static void wait_frames(GSGLOBAL *gsGlobal, GSFONTM *gsFontM, int frames, const char *msg) {
    u64 BgColor = GS_SETREG_RGBAQ(0x0D, 0x11, 0x17, 0x80, 0x00);
    u64 White   = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);

    for (int i = 0; i < frames; i++) {
        clear_screen(gsGlobal, BgColor);
        if (gsFontM && msg) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 150.0f, 210.0f, 2, 0.50f, White, msg);
        }
        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }
}

static void load_mx4sio_irx_modules(void) {
    int mod_res = 0;
    int mx4_res = -99;
    int r_sio2, r_pad, r_iom, r_bdm, r_fat, r_mx4;

    SifInitRpc(0);
    while (!SifIopReset("", 0)) {}
    while (!SifIopSync()) {}

    SifInitRpc(0);
    SifLoadFileInit();
    SifInitIopHeap();

    sbv_patch_enable_lmb();
    sbv_patch_disable_prefix_check();

    r_sio2 = SifExecModuleBuffer(sio2man_irx, size_sio2man_irx, 0, NULL, &mod_res);
    if (r_sio2 < 0) {
        r_sio2 = SifLoadModule("rom0:SIO2MAN", 0, NULL);
    }

    r_pad = SifExecModuleBuffer(padman_irx, size_padman_irx, 0, NULL, &mod_res);
    if (r_pad < 0) {
        r_pad = SifLoadModule("rom0:PADMAN", 0, NULL);
    }

    r_iom = SifExecModuleBuffer(iomanX_irx, size_iomanX_irx, 0, NULL, &mod_res);
    r_bdm = SifExecModuleBuffer(bdm_irx, size_bdm_irx, 0, NULL, &mod_res);
    r_fat = SifExecModuleBuffer(bdmfs_fatfs_irx, size_bdmfs_fatfs_irx, 0, NULL, &mod_res);
    r_mx4 = SifExecModuleBuffer(mx4sio_bd_irx, size_mx4sio_bd_irx, 0, NULL, &mx4_res);

    if (r_sio2 >= 0 && r_pad >= 0 && r_iom >= 0 && r_bdm >= 0 &&
        r_fat >= 0 && r_mx4 >= 0 && mx4_res == 0) {
        snprintf(mx4_status, sizeof(mx4_status), "OK");
    } else {
        snprintf(mx4_status, sizeof(mx4_status), "S%d P%d I%d B%d F%d M%d(%d)",
                 r_sio2, r_pad, r_iom, r_bdm, r_fat, r_mx4, mx4_res);
    }
}

static void init_video(GSGLOBAL **gsGlobal, GSFONTM **gsFontM) {
    u64 Black = GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x80, 0x00);

    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC,
                D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
    dmaKit_chan_init(DMA_CHANNEL_GIF);

    *gsGlobal = gsKit_init_global();
    (*gsGlobal)->PrimAlphaEnable = GS_SETTING_ON;
    (*gsGlobal)->DoubleBuffering = GS_SETTING_ON;
    (*gsGlobal)->ZBuffering = GS_SETTING_OFF;

    gsKit_init_screen(*gsGlobal);
    gsKit_mode_switch(*gsGlobal, GS_ONESHOT);
    gsKit_set_test(*gsGlobal, GS_ZTEST_OFF);
    gsKit_set_primalpha(*gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);

    for (int i = 0; i < 2; i++) {
        clear_screen(*gsGlobal, Black);
        gsKit_queue_exec(*gsGlobal);
        gsKit_sync_flip(*gsGlobal);
    }

    *gsFontM = gsKit_init_fontm();
    if (*gsFontM) {
        gsKit_fontm_upload(*gsGlobal, *gsFontM);
    }

    memset(&emu_tex, 0, sizeof(emu_tex));
    memset(emu_fb, 0, sizeof(emu_fb));
    emu_tex.Width = 512;
    emu_tex.Height = 256;
    emu_tex.PSM = GS_PSM_CT16;
    emu_tex.Filter = GS_FILTER_NEAREST;
    emu_tex.TBW = 8;
    emu_tex.Mem = (u32 *)emu_fb;
    emu_tex.Vram = gsKit_vram_alloc(*gsGlobal,
                                    gsKit_texture_size(512, 256, GS_PSM_CT16),
                                    GSKIT_ALLOC_USERBUFFER);
}

static void play_boot_splash(GSGLOBAL *gsGlobal, GSFONTM *gsFontM) {
    u64 Black = GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x80, 0x00);

    for (int frame = 0; frame <= 90; frame++) {
        u32 factor = (frame < 60) ? (u32)frame : 60U;
        u8 o_r = (u8)((0xFFU * factor) / 60U);
        u8 o_g = (u8)((0x6AU * factor) / 60U);
        u8 b_g = (u8)((0x55U * factor) / 60U);
        u8 b_b = (u8)((0xFFU * factor) / 60U);
        u8 w_c = (u8)((0xFFU * factor) / 60U);

        u64 Orange = GS_SETREG_RGBAQ(o_r, o_g, 0x00, 0x80, 0x00);
        u64 Blue   = GS_SETREG_RGBAQ(0x00, b_g, b_b, 0x80, 0x00);
        u64 White  = GS_SETREG_RGBAQ(w_c, w_c, w_c, 0x80, 0x00);

        clear_screen(gsGlobal, Black);

        gsGlobal->PrimAlphaEnable = GS_SETTING_OFF;
        gsKit_prim_quad(gsGlobal,
            320.0f, 120.0f,
            380.0f, 200.0f,
            260.0f, 200.0f,
            320.0f, 280.0f,
            2, Orange);
        gsKit_prim_triangle(gsGlobal,
            320.0f, 120.0f,
            380.0f, 200.0f,
            320.0f, 200.0f,
            3, Blue);
        gsGlobal->PrimAlphaEnable = GS_SETTING_ON;

        if (gsFontM) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 185.0f, 305.0f, 4, 0.78f, White, "PS1 RETRO - DASHJEEP");
        }

        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }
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

static int can_open_dir(const char *path) {
    DIR *d = opendir(path);
    if (!d) return 0;
    closedir(d);
    return 1;
}

static void scan_directory(const char *base_path, int allow_subdirs) {
    DIR *d = opendir(base_path);
    if (!d) return;

    int found_before = game_count;
    struct dirent *dir;

    while ((dir = readdir(d)) != NULL && game_count < MAX_GAMES) {
        if (dir->d_name[0] == '.') continue;

        char full_path[512];
        if (join_path(base_path, dir->d_name, full_path, sizeof(full_path)) != 0) {
            continue;
        }

        size_t len = strlen(dir->d_name);
        if (len > 4 && strcasecmp(dir->d_name + len - 4, ".cue") == 0) {
            int err = ps1_parse_cue(full_path, &games[game_count]);
            if (err == 0) {
                ps1_inspect_disc(&games[game_count]);
                snprintf(game_cue_paths[game_count],
                         sizeof(game_cue_paths[game_count]),
                         "%s", full_path);
                game_count++;
            } else {
                ignored_cues++;
                snprintf(last_cue_error, sizeof(last_cue_error),
                         "Erro(%d): %.32s", err, dir->d_name);
            }
        } else if (allow_subdirs) {
            struct stat st;
            if (stat(full_path, &st) == 0 && S_ISDIR(st.st_mode)) {
                scan_directory(full_path, 0);
            }
        }
    }

    closedir(d);

    if (game_count > found_before && strcmp(active_source, "NENHUMA") == 0) {
        snprintf(active_source, sizeof(active_source), "%s", base_path);
    }
}

static void rescan_all_sources(void) {
    game_count = 0;
    selected = 0;
    scroll_offset = 0;
    ignored_cues = 0;
    last_cue_error[0] = '\0';
    memset(game_cue_paths, 0, sizeof(game_cue_paths));
    snprintf(active_source, sizeof(active_source), "NENHUMA");

    mass_mounted = can_open_dir("mass0:/") || can_open_dir("mass1:/");

    scan_directory("mass0:/PS1", 1);
    if (game_count == 0) scan_directory("mass0:/", 0);
    if (game_count == 0) scan_directory("mass1:/PS1", 1);
    if (game_count == 0) scan_directory("mass1:/", 0);

    if (mass_mounted) {
        ps1_bios_auto_load(&bios_info);
    } else {
        ps1_bios_init(&bios_info);
    }
}

static uint16_t map_ps2_to_ps1_pad(u32 paddata) {
    uint16_t mask = 0U;
    if (paddata & PAD_SELECT)   mask |= 0x0001U;
    if (paddata & PAD_START)    mask |= 0x0008U;
    if (paddata & PAD_UP)       mask |= 0x0010U;
    if (paddata & PAD_RIGHT)    mask |= 0x0020U;
    if (paddata & PAD_DOWN)     mask |= 0x0040U;
    if (paddata & PAD_LEFT)     mask |= 0x0080U;
    if (paddata & PAD_L2)       mask |= 0x0100U;
    if (paddata & PAD_R2)       mask |= 0x0200U;
    if (paddata & PAD_L1)       mask |= 0x0400U;
    if (paddata & PAD_R1)       mask |= 0x0800U;
    if (paddata & PAD_TRIANGLE) mask |= 0x1000U;
    if (paddata & PAD_CIRCLE)   mask |= 0x2000U;
    if (paddata & PAD_CROSS)    mask |= 0x4000U;
    if (paddata & PAD_SQUARE)   mask |= 0x8000U;
    return mask;
}

static void start_bios_emu(void) {
    if (!bios_info.loaded || !bios_info.valid) {
        snprintf(notice_msg, sizeof(notice_msg), "BIOS invalida ou ausente!");
        notice_frames = 120;
        return;
    }

    ps1_cdrom_init();
    ps1_pad_init();
    ps1_gpu_init();
    ps1_bus_init(ps1_bios_get_rom());
    ps1_cpu_init(&ps1_cpu);

    emu_vblanks = 0;
    emu_show_hud = 1;
    emu_speed_idx = 0;
    emu_game_mode = 0;
    view_mode = VIEW_EMU;
}

static void start_game_emu(GSGLOBAL *gsGlobal, GSFONTM *gsFontM, int idx) {
    if (!bios_info.loaded || !bios_info.valid) {
        snprintf(notice_msg, sizeof(notice_msg), "BIOS invalida ou ausente!");
        notice_frames = 120;
        return;
    }
    if (idx < 0 || idx >= game_count) {
        start_bios_emu();
        return;
    }
    if (!games[idx].exe_valid) {
        snprintf(notice_msg, sizeof(notice_msg), "PS-X EXE invalido neste disco!");
        notice_frames = 120;
        return;
    }

    wait_frames(gsGlobal, gsFontM, 2, "Abrindo CUE/BIN no MX4SIO...");

    ps1_cdrom_init();
    int cd_err = ps1_cdrom_open_cue(game_cue_paths[idx]);
    if (cd_err != 0) {
        ps1_cdrom_close();
        snprintf(notice_msg, sizeof(notice_msg), "Erro ao abrir CUE/BIN (%d)", cd_err);
        notice_frames = 150;
        return;
    }

    ps1_pad_init();
    ps1_gpu_init();
    ps1_bus_init(ps1_bios_get_rom());
    ps1_cpu_init(&ps1_cpu);
    ps1_cpu_arm_fastboot(&ps1_cpu, games[idx].exe_file_lba);

    emu_vblanks = 0;
    emu_show_hud = 1;
    emu_speed_idx = 0;
    emu_game_mode = 1;
    view_mode = VIEW_EMU;
}

static void draw_inspector(GSGLOBAL *gsGlobal, GSFONTM *gsFontM, const Ps1DiscImage *g) {
    u64 CardColor = GS_SETREG_RGBAQ(0x16, 0x1B, 0x22, 0x80, 0x00);
    u64 HeaderBg  = GS_SETREG_RGBAQ(0x1F, 0x6F, 0xEB, 0x80, 0x00);
    u64 OkColor   = GS_SETREG_RGBAQ(0x2E, 0xA0, 0x43, 0x80, 0x00);
    u64 WarnColor = GS_SETREG_RGBAQ(0xD2, 0x99, 0x22, 0x80, 0x00);
    u64 White     = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);
    u64 Gray      = GS_SETREG_RGBAQ(0x9E, 0xA7, 0xB3, 0x80, 0x00);

    char buf[160];

    draw_rect(gsGlobal, 24.0f, 74.0f, 616.0f, 380.0f, 1, CardColor);
    draw_rect(gsGlobal, 24.0f, 74.0f, 616.0f, 108.0f, 2, HeaderBg);

    if (!gsFontM) return;

    snprintf(buf, sizeof(buf), "INSPETOR: %.30s", g->display_name);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 36.0f, 82.0f, 3, 0.50f, White, buf);

    snprintf(buf, sizeof(buf), "ID / BOOT: %s | Regiao: %s", g->game_id, g->region);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 120.0f, 3, 0.45f, White, buf);

    snprintf(buf, sizeof(buf), "Tamanho: %u MB | Setores: %u (%u B)",
             (unsigned int)g->total_size_mb,
             (unsigned int)g->total_sectors,
             (unsigned int)g->sector_size);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 146.0f, 3, 0.42f, Gray, buf);

    snprintf(buf, sizeof(buf), "CUE: %u fx | Dados:%u | Audio:%u | .bin:%u",
             (unsigned int)g->track_count,
             (unsigned int)g->data_track_count,
             (unsigned int)g->audio_track_count,
             (unsigned int)g->bin_count);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 172.0f, 3, 0.41f, Gray, buf);

    snprintf(buf, sizeof(buf), "CNF:%s | TCB:%X | EV:%X | STK:%08X",
             g->cnf_found ? "OK" : "NAO",
             (unsigned int)g->cnf_tcb,
             (unsigned int)g->cnf_event,
             (unsigned int)g->cnf_stack);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 200.0f, 3, 0.41f, White, buf);

    if (g->exe_valid) {
        snprintf(buf, sizeof(buf), "EXE: PC=%08X GP=%08X RAM=%08X",
                 (unsigned int)g->exe_pc,
                 (unsigned int)g->exe_gp,
                 (unsigned int)g->exe_load_addr);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 228.0f, 3, 0.42f, White, buf);

        snprintf(buf, sizeof(buf), "SP=%08X (+%X) | Code=%u KB | LBA=%u",
                 (unsigned int)g->exe_sp_base,
                 (unsigned int)g->exe_sp_offset,
                 (unsigned int)(g->exe_text_size / 1024),
                 (unsigned int)g->exe_file_lba);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 254.0f, 3, 0.42f, Gray, buf);
    }

    if (bios_info.loaded && bios_info.valid) {
        snprintf(buf, sizeof(buf), "BIOS: OK | CRC %08X | RAM 512 KB",
                 (unsigned int)bios_info.crc32);
    } else if (bios_info.found) {
        snprintf(buf, sizeof(buf), "BIOS: INVALIDA (%.22s | %u B)",
                 bios_info.filename, (unsigned int)bios_info.file_size);
    } else {
        snprintf(buf, sizeof(buf), "BIOS: Nao encontrada (PS1/BIOS/)");
    }
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 282.0f, 3, 0.41f, Gray, buf);

    if (g->exe_valid) {
        draw_rect(gsGlobal, 38.0f, 312.0f, 602.0f, 346.0f, 2, OkColor);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 52.0f, 321.0f, 3, 0.42f, White, "STATUS: PRONTO | [START]/[X] INICIAR JOGO");
    } else {
        draw_rect(gsGlobal, 38.0f, 312.0f, 602.0f, 346.0f, 2, WarnColor);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 52.0f, 321.0f, 3, 0.42f, White, "STATUS: CABECALHO PS-X EXE NAO ENCONTRADO");
    }

    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 356.0f, 3, 0.38f, Gray, "[O] Voltar | [QUAD] BIOS | [START] Jogar (Fast Boot)");
}

static void draw_bios_view(GSGLOBAL *gsGlobal, GSFONTM *gsFontM, const Ps1BiosInfo *b) {
    u64 CardColor = GS_SETREG_RGBAQ(0x16, 0x1B, 0x22, 0x80, 0x00);
    u64 HeaderBg  = GS_SETREG_RGBAQ(0x1F, 0x6F, 0xEB, 0x80, 0x00);
    u64 OkColor   = GS_SETREG_RGBAQ(0x2E, 0xA0, 0x43, 0x80, 0x00);
    u64 WarnColor = GS_SETREG_RGBAQ(0xD2, 0x99, 0x22, 0x80, 0x00);
    u64 White     = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);
    u64 Gray      = GS_SETREG_RGBAQ(0x9E, 0xA7, 0xB3, 0x80, 0x00);

    char buf[160];

    draw_rect(gsGlobal, 24.0f, 74.0f, 616.0f, 380.0f, 1, CardColor);
    draw_rect(gsGlobal, 24.0f, 74.0f, 616.0f, 108.0f, 2, HeaderBg);

    if (!gsFontM) return;

    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 36.0f, 82.0f, 3, 0.50f, White, "BIOS PS1 - DIAGNOSTICO");

    snprintf(buf, sizeof(buf), "Arquivo: %.38s", b->found ? b->filename : "Nao encontrado");
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 122.0f, 3, 0.44f, White, buf);

    snprintf(buf, sizeof(buf), "Caminho: %.42s", b->found ? b->path : "mass0:/PS1/BIOS/SCPH1001.bin");
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 148.0f, 3, 0.40f, Gray, buf);

    if (b->found) {
        snprintf(buf, sizeof(buf), "Tamanho: %u bytes (%u KB)",
                 (unsigned int)b->file_size,
                 (unsigned int)(b->file_size / 1024U));
    } else {
        snprintf(buf, sizeof(buf), "Tamanho esperado: %u bytes (512 KB)", (unsigned int)PS1_BIOS_SIZE);
    }
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 174.0f, 3, 0.42f, Gray, buf);

    snprintf(buf, sizeof(buf), "Versao: %.40s", b->version);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 200.0f, 3, 0.42f, White, buf);

    if (b->loaded && b->valid) {
        snprintf(buf, sizeof(buf), "Regiao: %s | CRC32: %08X",
                 b->region, (unsigned int)b->crc32);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 226.0f, 3, 0.43f, White, buf);

        snprintf(buf, sizeof(buf), "Reset Vector (0xBFC00000): %08X",
                 (unsigned int)b->entry_word);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 252.0f, 3, 0.42f, Gray, buf);

        draw_rect(gsGlobal, 38.0f, 290.0f, 602.0f, 326.0f, 2, OkColor);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 52.0f, 299.0f, 3, 0.41f, White, "STATUS: BIOS PRONTA | [START] RODAR BIOS PURA");
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 334.0f, 3, 0.37f, Gray, "Fase 5: Fast Boot + CD + Pad (sem GTE/MDEC/som).");
    } else if (b->found) {
        draw_rect(gsGlobal, 38.0f, 290.0f, 602.0f, 326.0f, 2, WarnColor);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 52.0f, 299.0f, 3, 0.41f, White, "STATUS: BIOS INVALIDA (ESPERADO 512 KB)");
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 334.0f, 3, 0.38f, Gray, "Use uma BIOS PS1 de 512 KB (ex.: SCPH1001.bin).");
    } else {
        draw_rect(gsGlobal, 38.0f, 290.0f, 602.0f, 326.0f, 2, WarnColor);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 52.0f, 299.0f, 3, 0.41f, White, "STATUS: BIOS NAO ENCONTRADA");
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 334.0f, 3, 0.38f, Gray, "Copie para mass0:/PS1/BIOS/SCPH1001.bin");
    }

    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 356.0f, 3, 0.38f, Gray, "[O] Voltar | [SELECT] Scan | [START] Boot BIOS");
}

static void render_emu_frame(GSGLOBAL *gsGlobal, GSFONTM *gsFontM) {
    u64 Black  = GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x80, 0x00);
    u64 HudBg  = GS_SETREG_RGBAQ(0x0D, 0x11, 0x17, 0x80, 0x00);
    u64 White  = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);
    u64 Gray   = GS_SETREG_RGBAQ(0x9E, 0xA7, 0xB3, 0x80, 0x00);
    u64 TexCol = GS_SETREG_RGBAQ(0x80, 0x80, 0x80, 0x80, 0x00);

    ps1_cpu_step_batch(&ps1_cpu, speed_steps[emu_speed_idx]);

    ps1_gpu_vblank();
    ps1_bus_raise_irq(0U);
    emu_vblanks++;

    int w_out = 320, h_out = 240;
    ps1_gpu_blit_to_gs512x256(emu_fb, &w_out, &h_out);
    FlushCache(0);
    gsKit_texture_send((u32 *)emu_tex.Mem, emu_tex.Width, emu_tex.Height,
                       emu_tex.Vram, emu_tex.PSM, emu_tex.TBW, GS_CLUT_NONE);

    clear_screen(gsGlobal, Black);

    gsGlobal->PrimAlphaEnable = GS_SETTING_OFF;
    gsKit_set_test(gsGlobal, GS_ZTEST_OFF);
    gsKit_prim_sprite_texture(gsGlobal, &emu_tex,
                              0.0f, 0.0f,
                              0.0f, 0.0f,
                              (float)gsGlobal->Width, (float)gsGlobal->Height,
                              (float)w_out, (float)h_out,
                              1, TexCol);
    gsGlobal->PrimAlphaEnable = GS_SETTING_ON;

    if (emu_show_hud && gsFontM) {
        char buf[160];
        char fb_str[12];
        if (!emu_game_mode) {
            snprintf(fb_str, sizeof(fb_str), "OFF");
        } else if (ps1_cpu.fastboot_status == 1) {
            snprintf(fb_str, sizeof(fb_str), "WAIT");
        } else if (ps1_cpu.fastboot_status == 2) {
            snprintf(fb_str, sizeof(fb_str), "OK");
        } else {
            snprintf(fb_str, sizeof(fb_str), "E%d", ps1_cpu.fastboot_status);
        }

        draw_rect(gsGlobal, 16.0f, 18.0f, 624.0f, 82.0f, 2, HudBg);
        snprintf(buf, sizeof(buf), "PC:%08X INSN:%uK VBL:%u FB:%s %s",
                 (unsigned int)ps1_cpu.pc,
                 (unsigned int)(ps1_cpu.insn_count / 1000ULL),
                 (unsigned int)emu_vblanks,
                 fb_str,
                 speed_labels[emu_speed_idx]);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 26.0f, 24.0f, 3, 0.35f, White, buf);

        snprintf(buf, sizeof(buf), "GP0:%u DMA:%u CD:%u/%02X/%u EXC:%u UNK:%u D:%s",
                 (unsigned int)ps1_gpu_get_gp0_count(),
                 (unsigned int)ps1_bus_get_dma_count(),
                 (unsigned int)ps1_cdrom_get_cmd_count(),
                 (unsigned int)ps1_cdrom_get_last_cmd(),
                 (unsigned int)ps1_cdrom_get_read_count(),
                 (unsigned int)ps1_cpu.exception_count,
                 (unsigned int)ps1_cpu.unknown_count,
                 ps1_gpu_is_display_disabled() ? "OFF" : "ON");
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 26.0f, 42.0f, 3, 0.33f, Gray, buf);

        const char *tty = ps1_bus_get_tty();
        if (ps1_cpu.unknown_count > 0U) {
            snprintf(buf, sizeof(buf), "UNK:%08X TTY:%.34s",
                     (unsigned int)ps1_cpu.last_unknown_op,
                     (tty && tty[0]) ? tty : "(vazio)");
        } else {
            snprintf(buf, sizeof(buf), "TTY:%.50s",
                     (tty && tty[0]) ? tty : "(vazio)");
        }
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 26.0f, 60.0f, 3, 0.33f, White, buf);

        draw_rect(gsGlobal, 16.0f, 386.0f, 624.0f, 412.0f, 2, HudBg);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 26.0f, 391.0f, 3, 0.34f, Gray,
                                 "[SEL+L1]HUD  [SEL+R1]Vel  [L3+R3]Menu");
    }
}

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    ps1_bios_init(&bios_info);
    load_mx4sio_irx_modules();

    GSGLOBAL *gsGlobal = NULL;
    GSFONTM *gsFontM = NULL;
    init_video(&gsGlobal, &gsFontM);

    play_boot_splash(gsGlobal, gsFontM);

    padInit(0);
    padPortOpen(0, 0, padBuf);

    rescan_all_sources();
    for (int retry = 0; retry < 3 && !mass_mounted; retry++) {
        wait_frames(gsGlobal, gsFontM, 60, "Aguardando cartao MX4SIO...");
        rescan_all_sources();
    }

    struct padButtonStatus buttons;
    u32 old_pad = 0;

    u64 BgColor   = GS_SETREG_RGBAQ(0x0D, 0x11, 0x17, 0x80, 0x00);
    u64 CardColor = GS_SETREG_RGBAQ(0x16, 0x1B, 0x22, 0x80, 0x00);
    u64 SelColor  = GS_SETREG_RGBAQ(0x1F, 0x6F, 0xEB, 0x80, 0x00);
    u64 WarnColor = GS_SETREG_RGBAQ(0xD2, 0x99, 0x22, 0x80, 0x00);
    u64 White     = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);
    u64 Gray      = GS_SETREG_RGBAQ(0x9E, 0xA7, 0xB3, 0x80, 0x00);

    char line_buf[160];

    while (1) {
        int pad_state = padGetState(0, 0);
        if (pad_state == PAD_STATE_STABLE || pad_state == PAD_STATE_FINDCTP1) {
            if (padRead(0, 0, &buttons) != 0) {
                u32 paddata = 0xFFFFU ^ (u32)buttons.btns;
                u32 new_pad = paddata & ~old_pad;
                old_pad = paddata;

                if (view_mode == VIEW_EMU) {
                    int exit_l3r3 = ((paddata & (PAD_L3 | PAD_R3)) == (PAD_L3 | PAD_R3)) &&
                                    ((new_pad & (PAD_L3 | PAD_R3)) != 0U);
                    int exit_alt  = ((paddata & (PAD_L2 | PAD_R2 | PAD_SELECT)) == (PAD_L2 | PAD_R2 | PAD_SELECT)) &&
                                    ((new_pad & (PAD_L2 | PAD_R2 | PAD_SELECT)) != 0U);
                    int hotkey_hit = 0;

                    if (exit_l3r3 || exit_alt) {
                        ps1_cdrom_close();
                        ps1_pad_set_buttons(0U);
                        view_mode = VIEW_BROWSER;
                        continue;
                    }
                    if ((paddata & PAD_SELECT) && (new_pad & PAD_L1)) {
                        emu_show_hud ^= 1;
                        hotkey_hit = 1;
                    }
                    if ((paddata & PAD_SELECT) && (new_pad & PAD_R1)) {
                        emu_speed_idx = (emu_speed_idx + 1) % 3;
                        hotkey_hit = 1;
                    }

                    ps1_pad_set_buttons(hotkey_hit ? 0U : map_ps2_to_ps1_pad(paddata));
                } else if (view_mode == VIEW_BROWSER) {
                    if (game_count > 0) {
                        if (new_pad & PAD_DOWN) selected = (selected + 1) % game_count;
                        if (new_pad & PAD_UP) selected = (selected - 1 + game_count) % game_count;
                        if (new_pad & PAD_CROSS) view_mode = VIEW_INSPECTOR;

                        if (selected < scroll_offset) {
                            scroll_offset = selected;
                        } else if (selected >= scroll_offset + VISIBLE_GAMES) {
                            scroll_offset = selected - VISIBLE_GAMES + 1;
                        }
                    }

                    if (new_pad & PAD_SQUARE) view_mode = VIEW_BIOS;
                    if (new_pad & PAD_START) {
                        if (game_count > 0) start_game_emu(gsGlobal, gsFontM, selected);
                        else start_bios_emu();
                    }

                    if ((new_pad & PAD_TRIANGLE) || (new_pad & PAD_SELECT)) {
                        wait_frames(gsGlobal, gsFontM, 15, "Reescaneando MX4SIO...");
                        rescan_all_sources();
                    }
                } else if (view_mode == VIEW_INSPECTOR) {
                    if (new_pad & PAD_SQUARE) view_mode = VIEW_BIOS;
                    else if ((new_pad & PAD_START) || (new_pad & PAD_CROSS)) {
                        start_game_emu(gsGlobal, gsFontM, selected);
                    } else if ((new_pad & PAD_CIRCLE) || (new_pad & PAD_TRIANGLE)) {
                        view_mode = VIEW_BROWSER;
                    }
                } else if (view_mode == VIEW_BIOS) {
                    if (new_pad & PAD_SELECT) {
                        wait_frames(gsGlobal, gsFontM, 15, "Reescaneando BIOS...");
                        rescan_all_sources();
                    } else if (new_pad & PAD_START) {
                        start_bios_emu();
                    } else if ((new_pad & PAD_CIRCLE) || (new_pad & PAD_TRIANGLE)) {
                        view_mode = VIEW_BROWSER;
                    }
                }
            }
        }

        if (view_mode == VIEW_EMU) {
            render_emu_frame(gsGlobal, gsFontM);
            gsKit_queue_exec(gsGlobal);
            gsKit_sync_flip(gsGlobal);
            continue;
        }

        clear_screen(gsGlobal, BgColor);

        draw_rect(gsGlobal, 20.0f, 18.0f, 620.0f, 62.0f, 1, SelColor);
        if (gsFontM) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 34.0f, 28.0f, 2, 0.72f, White, "PS1 RETRO - DASHJEEP");
        }

        if (view_mode == VIEW_INSPECTOR && game_count > 0) {
            draw_inspector(gsGlobal, gsFontM, &games[selected]);
        } else if (view_mode == VIEW_BIOS) {
            draw_bios_view(gsGlobal, gsFontM, &bios_info);
        } else {
            if (game_count == 0) {
                draw_rect(gsGlobal, 30.0f, 90.0f, 610.0f, 224.0f, 1, CardColor);
                if (gsFontM) {
                    if (!mass_mounted) {
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 108.0f, 2, 0.50f, White, "Cartao MX4SIO nao montado.");
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 134.0f, 2, 0.40f, Gray, "Confirme o MX4SIO no Slot 2 (FAT32/exFAT).");
                    } else {
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 108.0f, 2, 0.50f, White, "MX4SIO OK - Nenhum .cue valido encontrado.");
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 134.0f, 2, 0.40f, Gray, "Coloque .bin + .cue em mass0:/PS1/.");
                    }

                    if (ignored_cues > 0) {
                        snprintf(line_buf, sizeof(line_buf), "CUE ignorados: %d | %s", ignored_cues, last_cue_error);
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 162.0f, 2, 0.38f, White, line_buf);
                    }

                    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 192.0f, 2, 0.39f, Gray, "[SELECT] Re-escanear | [START] Testar BIOS");
                }
            } else {
                int end = scroll_offset + VISIBLE_GAMES;
                if (end > game_count) end = game_count;

                for (int i = scroll_offset; i < end; i++) {
                    int row = i - scroll_offset;
                    float y1 = 76.0f + (row * 44.0f);
                    float y2 = y1 + 38.0f;
                    u64 color = (i == selected) ? SelColor : CardColor;

                    draw_rect(gsGlobal, 30.0f, y1, 610.0f, y2, 1, color);

                    snprintf(line_buf, sizeof(line_buf), "%.22s [%s|%uM%s]",
                             games[i].display_name,
                             games[i].game_id,
                             (unsigned int)games[i].total_size_mb,
                             games[i].exe_valid ? "|OK" : "");
                    if (gsFontM) {
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 40.0f, y1 + 11.0f, 2, 0.42f, White, line_buf);
                    }
                }
            }
        }

        if (notice_frames > 0 && gsFontM) {
            draw_rect(gsGlobal, 120.0f, 344.0f, 520.0f, 376.0f, 4, WarnColor);
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 140.0f, 352.0f, 5, 0.43f, White, notice_msg);
            notice_frames--;
        }

        if (gsFontM) {
            const char *bios_short = (bios_info.loaded && bios_info.valid) ? "OK"
                                   : (bios_info.found ? "ERR" : "NAO");

            snprintf(line_buf, sizeof(line_buf), "Fonte: %s | Jogos:%d | SD:%s | BIOS:%s",
                     active_source, game_count, mass_mounted ? "OK" : "NAO", bios_short);
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 26.0f, 388.0f, 2, 0.37f, Gray, line_buf);

            snprintf(line_buf, sizeof(line_buf), "MX4:%s | [X] Info [QUAD] BIOS [START] Jogar [SEL] Scan", mx4_status);
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 26.0f, 408.0f, 2, 0.35f, Gray, line_buf);
        }

        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }

    return 0;
}
