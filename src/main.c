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

#define MAX_GAMES       64
#define VISIBLE_GAMES   7
#define VIEW_BROWSER    0
#define VIEW_INSPECTOR  1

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
static int game_count = 0;
static int selected = 0;
static int scroll_offset = 0;
static int view_mode = VIEW_BROWSER;
static int mass_mounted = 0;
static int ignored_cues = 0;
static char active_source[64] = "NENHUMA";
static char mx4_status[48] = "PENDENTE";
static char last_cue_error[96] = "";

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
    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC,
                D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
    dmaKit_chan_init(DMA_CHANNEL_GIF);

    *gsGlobal = gsKit_init_global();
    (*gsGlobal)->PrimAlphaEnable = GS_SETTING_ON;
    (*gsGlobal)->DoubleBuffering = GS_SETTING_ON;
    (*gsGlobal)->ZBuffering = GS_SETTING_OFF;

    gsKit_init_screen(*gsGlobal);
    gsKit_set_test(*gsGlobal, GS_ZTEST_OFF);
    gsKit_mode_switch(*gsGlobal, GS_ONESHOT);

    *gsFontM = gsKit_init_fontm();
    if (*gsFontM) {
        gsKit_fontm_upload(*gsGlobal, *gsFontM);
    }
}

static void play_boot_splash(GSGLOBAL *gsGlobal, GSFONTM *gsFontM) {
    u64 Black = GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x80, 0x00);

    for (int frame = 0; frame <= 90; frame++) {
        u8 alpha = (frame < 60) ? (u8)((frame * 0x80) / 60) : 0x80;
        u64 Orange = GS_SETREG_RGBAQ(0xFF, 0x6A, 0x00, alpha, 0x00);
        u64 Blue   = GS_SETREG_RGBAQ(0x00, 0x55, 0xFF, alpha, 0x00);
        u64 White  = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, alpha, 0x00);

        gsKit_clear(gsGlobal, Black);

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

        if (gsFontM) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 195.0f, 305.0f, 4, 0.8f, White, "PS1 RETRO - DASHJEEP");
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
    snprintf(active_source, sizeof(active_source), "NENHUMA");

    mass_mounted = can_open_dir("mass0:/") || can_open_dir("mass1:/");

    scan_directory("mass0:/PS1", 1);
    if (game_count == 0) scan_directory("mass0:/", 0);
    if (game_count == 0) scan_directory("mass1:/PS1", 1);
    if (game_count == 0) scan_directory("mass1:/", 0);
}

static void wait_frames(GSGLOBAL *gsGlobal, GSFONTM *gsFontM, int frames, const char *msg) {
    u64 BgColor = GS_SETREG_RGBAQ(0x0D, 0x11, 0x17, 0x80, 0x00);
    u64 White   = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);

    for (int i = 0; i < frames; i++) {
        gsKit_clear(gsGlobal, BgColor);
        if (gsFontM && msg) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 170.0f, 210.0f, 2, 0.52f, White, msg);
        }
        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }
}

static void draw_inspector(GSGLOBAL *gsGlobal, GSFONTM *gsFontM, const Ps1DiscImage *g) {
    u64 CardColor  = GS_SETREG_RGBAQ(0x16, 0x1B, 0x22, 0x80, 0x00);
    u64 HeaderBg   = GS_SETREG_RGBAQ(0x1F, 0x6F, 0xEB, 0x80, 0x00);
    u64 OkColor    = GS_SETREG_RGBAQ(0x2E, 0xA0, 0x43, 0x80, 0x00);
    u64 WarnColor  = GS_SETREG_RGBAQ(0xD2, 0x99, 0x22, 0x80, 0x00);
    u64 White      = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);
    u64 Gray       = GS_SETREG_RGBAQ(0x9E, 0xA7, 0xB3, 0x80, 0x00);

    char buf[160];

    gsKit_prim_sprite(gsGlobal, 24.0f, 74.0f, 616.0f, 386.0f, 1, CardColor);
    gsKit_prim_sprite(gsGlobal, 24.0f, 74.0f, 616.0f, 108.0f, 2, HeaderBg);

    if (!gsFontM) return;

    snprintf(buf, sizeof(buf), "INSPETOR: %.34s", g->display_name);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 36.0f, 82.0f, 3, 0.56f, White, buf);

    snprintf(buf, sizeof(buf), "ID / BOOT: %s  |  Regiao: %s", g->game_id, g->region);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 122.0f, 3, 0.50f, White, buf);

    snprintf(buf, sizeof(buf), "Tamanho: %u MB  |  Setores: %u (%u B)",
             (unsigned int)g->total_size_mb,
             (unsigned int)g->total_sectors,
             (unsigned int)g->sector_size);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 150.0f, 3, 0.46f, Gray, buf);

    snprintf(buf, sizeof(buf), "CUE: %u faixa(s)  |  Dados: %u  |  Audio CDDA: %u  |  .bin: %u",
             (unsigned int)g->track_count,
             (unsigned int)g->data_track_count,
             (unsigned int)g->audio_track_count,
             (unsigned int)g->bin_count);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 176.0f, 3, 0.46f, Gray, buf);

    snprintf(buf, sizeof(buf), "SYSTEM.CNF: %s  |  TCB:%X  EVENT:%X  STACK:%08X",
             g->cnf_found ? "OK" : "NAO ACHADO",
             (unsigned int)g->cnf_tcb,
             (unsigned int)g->cnf_event,
             (unsigned int)g->cnf_stack);
    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 212.0f, 3, 0.45f, White, buf);

    if (g->exe_valid) {
        snprintf(buf, sizeof(buf), "PS-X EXE: PC=%08X  GP=%08X  RAM=%08X",
                 (unsigned int)g->exe_pc,
                 (unsigned int)g->exe_gp,
                 (unsigned int)g->exe_load_addr);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 246.0f, 3, 0.46f, White, buf);

        snprintf(buf, sizeof(buf), "SP=%08X (+%X)  |  Code=%u KB  |  LBA=%u",
                 (unsigned int)g->exe_sp_base,
                 (unsigned int)g->exe_sp_offset,
                 (unsigned int)(g->exe_text_size / 1024),
                 (unsigned int)g->exe_file_lba);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 272.0f, 3, 0.46f, Gray, buf);

        gsKit_prim_sprite(gsGlobal, 38.0f, 314.0f, 602.0f, 350.0f, 2, OkColor);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 52.0f, 324.0f, 3, 0.48f, White, "STATUS: PS-X EXE VALIDO - PRONTO P/ FASE 4 (CORE PS1)");
    } else {
        gsKit_prim_sprite(gsGlobal, 38.0f, 314.0f, 602.0f, 350.0f, 2, WarnColor);
        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 52.0f, 324.0f, 3, 0.48f, White, "STATUS: CABECALHO PS-X EXE NAO IDENTIFICADO");
    }

    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 38.0f, 362.0f, 3, 0.42f, Gray, "[O] / [TRIANGULO] Voltar para lista");
}

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    load_mx4sio_irx_modules();

    GSGLOBAL *gsGlobal = NULL;
    GSFONTM *gsFontM = NULL;
    init_video(&gsGlobal, &gsFontM);

    // 1. Abertura estilo PS1 (da tempo inicial para o MX4SIO enumerar)
    play_boot_splash(gsGlobal, gsFontM);

    // 2. Controle na Porta 0
    padInit(0);
    padPortOpen(0, 0, padBuf);

    // 3. Escaneia cartao SD via MX4SIO (com ate 3 retries se ainda nao montou)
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
    u64 White     = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);
    u64 Gray      = GS_SETREG_RGBAQ(0x9E, 0xA7, 0xB3, 0x80, 0x00);

    char line_buf[160];

    while (1) {
        int pad_state = padGetState(0, 0);
        if (pad_state == PAD_STATE_STABLE || pad_state == PAD_STATE_FINDCTP1) {
            if (padRead(0, 0, &buttons) != 0) {
                u32 paddata = 0xFFFF ^ buttons.btns;
                u32 new_pad = paddata & ~old_pad;
                old_pad = paddata;

                if (view_mode == VIEW_BROWSER) {
                    if (game_count > 0) {
                        if (new_pad & PAD_DOWN) {
                            selected = (selected + 1) % game_count;
                        }
                        if (new_pad & PAD_UP) {
                            selected = (selected - 1 + game_count) % game_count;
                        }
                        if (new_pad & PAD_CROSS) {
                            view_mode = VIEW_INSPECTOR;
                        }

                        if (selected < scroll_offset) {
                            scroll_offset = selected;
                        } else if (selected >= scroll_offset + VISIBLE_GAMES) {
                            scroll_offset = selected - VISIBLE_GAMES + 1;
                        }
                    }

                    if ((new_pad & PAD_TRIANGLE) || (new_pad & PAD_SELECT)) {
                        wait_frames(gsGlobal, gsFontM, 15, "Reescaneando MX4SIO...");
                        rescan_all_sources();
                    }
                } else if (view_mode == VIEW_INSPECTOR) {
                    if ((new_pad & PAD_CIRCLE) || (new_pad & PAD_TRIANGLE)) {
                        view_mode = VIEW_BROWSER;
                    }
                }
            }
        }

        gsKit_clear(gsGlobal, BgColor);

        // Barra superior
        gsKit_prim_sprite(gsGlobal, 20.0f, 18.0f, 620.0f, 62.0f, 1, SelColor);
        if (gsFontM) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 34.0f, 28.0f, 2, 0.72f, White, "PS1 RETRO - DASHJEEP");
        }

        if (view_mode == VIEW_INSPECTOR && game_count > 0) {
            draw_inspector(gsGlobal, gsFontM, &games[selected]);
        } else {
            if (game_count == 0) {
                gsKit_prim_sprite(gsGlobal, 30.0f, 90.0f, 610.0f, 224.0f, 1, CardColor);
                if (gsFontM) {
                    if (!mass_mounted) {
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 108.0f, 2, 0.52f, White, "Cartao MX4SIO nao montado.");
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 134.0f, 2, 0.42f, Gray, "Confirme o MX4SIO no Slot 2 e formato FAT32/exFAT.");
                    } else {
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 108.0f, 2, 0.52f, White, "MX4SIO OK - Nenhum .cue valido encontrado.");
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 134.0f, 2, 0.42f, Gray, "Coloque .bin + .cue na pasta PS1/ na raiz do SD.");
                    }

                    if (ignored_cues > 0) {
                        snprintf(line_buf, sizeof(line_buf), "CUE ignorados: %d | %s", ignored_cues, last_cue_error);
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 162.0f, 2, 0.40f, White, line_buf);
                    }

                    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 46.0f, 192.0f, 2, 0.41f, Gray, "Pressione [TRIANGULO] ou [SELECT] para reescanear.");
                }
            } else {
                int end = scroll_offset + VISIBLE_GAMES;
                if (end > game_count) end = game_count;

                for (int i = scroll_offset; i < end; i++) {
                    int row = i - scroll_offset;
                    float y1 = 76.0f + (row * 44.0f);
                    float y2 = y1 + 38.0f;
                    u64 color = (i == selected) ? SelColor : CardColor;

                    gsKit_prim_sprite(gsGlobal, 30.0f, y1, 610.0f, y2, 1, color);

                    snprintf(line_buf, sizeof(line_buf), "%.28s  [%s | %uMB%s]",
                             games[i].display_name,
                             games[i].game_id,
                             (unsigned int)games[i].total_size_mb,
                             games[i].exe_valid ? " | OK" : "");
                    if (gsFontM) {
                        gsKit_fontm_print_scaled(gsGlobal, gsFontM, 42.0f, y1 + 10.0f, 2, 0.47f, White, line_buf);
                    }
                }
            }
        }

        // Rodape seguro para NTSC (640x448) e PAL (640x512)
        if (gsFontM) {
            snprintf(line_buf, sizeof(line_buf), "Fonte: %s | Jogos: %d | SD:%s",
                     active_source, game_count, mass_mounted ? "OK" : "NAO");
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 28.0f, 392.0f, 2, 0.40f, Gray, line_buf);

            snprintf(line_buf, sizeof(line_buf), "MX4:%s | [X] Info  [O] Voltar  [SEL] Scan", mx4_status);
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 28.0f, 412.0f, 2, 0.39f, Gray, line_buf);
        }

        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }

    return 0;
}
