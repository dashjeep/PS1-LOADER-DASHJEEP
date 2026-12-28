#include <tamtypes.h>
#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <gsKit.h>
#include <dmaKit.h>
#include <gsToolkit.h>
#include <libpad.h>
#include "cue_bin.h"

#define MAX_GAMES       64
#define VISIBLE_GAMES   7
#define VIEW_BROWSER    0
#define VIEW_INSPECTOR  1

extern unsigned char iomanX_irx[];
extern unsigned int size_iomanX_irx;
extern unsigned char bdm_irx[];
extern unsigned int size_bdm_irx;
extern unsigned char bdmfs_fatfs_irx[];
extern unsigned int size_bdmfs_fatfs_irx;
extern unsigned char usbd_irx[];
extern unsigned int size_usbd_irx;
extern unsigned char usbmass_bd_irx[];
extern unsigned int size_usbmass_bd_irx;

static char padBuf[256] __attribute__((aligned(64)));
static Ps1DiscImage games[MAX_GAMES];
static int game_count = 0;
static int selected = 0;
static int scroll_offset = 0;
static int view_mode = VIEW_BROWSER;
static char active_source[64] = "NENHUMA";
static char usb_status[32] = "PENDENTE";

static void load_usb_irx_modules(void) {
    int mod_res = 0;
    int r_iom, r_bdm, r_fat, r_usb, r_mass;

    sbv_patch_enable_lmb();
    sbv_patch_disable_prefix_check();

    r_iom  = SifExecModuleBuffer(iomanX_irx, size_iomanX_irx, 0, NULL, &mod_res);
    r_bdm  = SifExecModuleBuffer(bdm_irx, size_bdm_irx, 0, NULL, &mod_res);
    r_fat  = SifExecModuleBuffer(bdmfs_fatfs_irx, size_bdmfs_fatfs_irx, 0, NULL, &mod_res);
    r_usb  = SifExecModuleBuffer(usbd_irx, size_usbd_irx, 0, NULL, &mod_res);
    r_mass = SifExecModuleBuffer(usbmass_bd_irx, size_usbmass_bd_irx, 0, NULL, &mod_res);

    if (r_bdm >= 0 && r_fat >= 0 && r_usb >= 0 && r_mass >= 0) {
        snprintf(usb_status, sizeof(usb_status), "OK");
    } else {
        snprintf(usb_status, sizeof(usb_status), "MOD(%d/%d/%d/%d/%d)",
                 r_iom, r_bdm, r_fat, r_usb, r_mass);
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

static void scan_directory(const char *base_path) {
    DIR *d = opendir(base_path);
    if (!d) return;

    struct dirent *dir;
    while ((dir = readdir(d)) != NULL && game_count < MAX_GAMES) {
        size_t len = strlen(dir->d_name);
        if (len > 4 && strcasecmp(dir->d_name + len - 4, ".cue") == 0) {
            char full_path[512];
            int written = snprintf(full_path, sizeof(full_path), "%s%s", base_path, dir->d_name);
            if (written > 0 && (size_t)written < sizeof(full_path)) {
                if (ps1_parse_cue(full_path, &games[game_count]) == 0) {
                    ps1_inspect_disc(&games[game_count]);
                    game_count++;
                }
            }
        }
    }
    closedir(d);

    if (game_count > 0) {
        snprintf(active_source, sizeof(active_source), "%s", base_path);
    }
}

static void rescan_all_sources(void) {
    game_count = 0;
    selected = 0;
    scroll_offset = 0;
    snprintf(active_source, sizeof(active_source), "NENHUMA");

    scan_directory("mass0:/PS1/");
    if (game_count == 0) scan_directory("mass0:/");
    if (game_count == 0) scan_directory("mass:/PS1/");
    if (game_count == 0) scan_directory("host:PS1/");
    if (game_count == 0) scan_directory("host:");
}

static void wait_frames(GSGLOBAL *gsGlobal, GSFONTM *gsFontM, int frames, const char *msg) {
    u64 BgColor = GS_SETREG_RGBAQ(0x0D, 0x11, 0x17, 0x80, 0x00);
    u64 White   = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);

    for (int i = 0; i < frames; i++) {
        gsKit_clear(gsGlobal, BgColor);
        if (gsFontM && msg) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 190.0f, 210.0f, 2, 0.55f, White, msg);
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

    SifInitRpc(0);
    load_usb_irx_modules();
    SifLoadModule("rom0:SIO2MAN", 0, NULL);
    SifLoadModule("rom0:PADMAN", 0, NULL);

    GSGLOBAL *gsGlobal = NULL;
    GSFONTM *gsFontM = NULL;
    init_video(&gsGlobal, &gsFontM);

    // 1. Abertura estilo PS1 (tambem da tempo para o USB enumerar)
    play_boot_splash(gsGlobal, gsFontM);

    // 2. Controle na Porta 0
    padInit(0);
    padPortOpen(0, 0, padBuf);

    // 3. Escaneia fontes (.cue + .bin)
    rescan_all_sources();
    if (game_count == 0) {
        wait_frames(gsGlobal, gsFontM, 60, "Aguardando USB / BDM...");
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
                        wait_frames(gsGlobal, gsFontM, 15, "Reescaneando...");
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
                gsKit_prim_sprite(gsGlobal, 30.0f, 90.0f, 610.0f, 174.0f, 1, CardColor);
                if (gsFontM) {
                    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 48.0f, 108.0f, 2, 0.55f, White, "Nenhum arquivo .cue encontrado.");
                    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 48.0f, 134.0f, 2, 0.44f, Gray, "Coloque .bin + .cue em mass0:/PS1/ (USB) ou host:");
                    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 48.0f, 152.0f, 2, 0.42f, Gray, "Pressione [TRIANGULO] ou [SELECT] para reescanear.");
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
        snprintf(line_buf, sizeof(line_buf), "Fonte: %s  |  Jogos: %d  |  USB:%s  |  [X] Info  [SEL] Scan",
                 active_source, game_count, usb_status);
        if (gsFontM) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 28.0f, 404.0f, 2, 0.40f, Gray, line_buf);
        }

        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }

    return 0;
}
