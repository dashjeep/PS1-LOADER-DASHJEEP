#include <tamtypes.h>
#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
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

#define MAX_GAMES     64
#define VISIBLE_GAMES 7

static char padBuf[256] __attribute__((aligned(64)));
static Ps1DiscImage games[MAX_GAMES];
static int game_count = 0;
static int selected = 0;
static int scroll_offset = 0;
static char active_source[64] = "NENHUMA";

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
                    ps1_extract_game_id(&games[game_count]);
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

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    SifInitRpc(0);
    SifLoadModule("rom0:SIO2MAN", 0, NULL);
    SifLoadModule("rom0:PADMAN", 0, NULL);

    GSGLOBAL *gsGlobal = NULL;
    GSFONTM *gsFontM = NULL;
    init_video(&gsGlobal, &gsFontM);

    // 1. Abertura estilo PS1
    play_boot_splash(gsGlobal, gsFontM);

    // 2. Inicializa controle na Porta 0
    padInit(0);
    padPortOpen(0, 0, padBuf);

    // 3. Procura jogos .cue + .bin
    scan_directory("mass0:/PS1/");
    if (game_count == 0) scan_directory("mass:/PS1/");
    if (game_count == 0) scan_directory("host:PS1/");
    if (game_count == 0) scan_directory("host:");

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

                if (game_count > 0) {
                    if (new_pad & PAD_DOWN) {
                        selected = (selected + 1) % game_count;
                    }
                    if (new_pad & PAD_UP) {
                        selected = (selected - 1 + game_count) % game_count;
                    }

                    if (selected < scroll_offset) {
                        scroll_offset = selected;
                    } else if (selected >= scroll_offset + VISIBLE_GAMES) {
                        scroll_offset = selected - VISIBLE_GAMES + 1;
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

        // Rodape seguro para NTSC (640x448) e PAL (640x512)
        snprintf(line_buf, sizeof(line_buf), "Fonte: %s  |  Jogos: %d", active_source, game_count);
        if (gsFontM) {
            gsKit_fontm_print_scaled(gsGlobal, gsFontM, 34.0f, 402.0f, 2, 0.45f, Gray, line_buf);
        }

        if (game_count == 0) {
            gsKit_prim_sprite(gsGlobal, 30.0f, 90.0f, 610.0f, 162.0f, 1, CardColor);
            if (gsFontM) {
                gsKit_fontm_print_scaled(gsGlobal, gsFontM, 48.0f, 108.0f, 2, 0.55f, White, "Nenhum arquivo .cue encontrado.");
                gsKit_fontm_print_scaled(gsGlobal, gsFontM, 48.0f, 134.0f, 2, 0.45f, Gray, "Coloque os arquivos .bin + .cue em PS1/ (mass0:/PS1/ ou host:)");
            }
        } else {
            int end = scroll_offset + VISIBLE_GAMES;
            if (end > game_count) end = game_count;

            for (int i = scroll_offset; i < end; i++) {
                int row = i - scroll_offset;
                float y1 = 78.0f + (row * 44.0f);
                float y2 = y1 + 38.0f;
                u64 color = (i == selected) ? SelColor : CardColor;

                gsKit_prim_sprite(gsGlobal, 30.0f, y1, 610.0f, y2, 1, color);

                snprintf(line_buf, sizeof(line_buf), "%s  [%s - %u MB]",
                         games[i].display_name, games[i].game_id, games[i].bin_size_mb);
                if (gsFontM) {
                    gsKit_fontm_print_scaled(gsGlobal, gsFontM, 42.0f, y1 + 10.0f, 2, 0.50f, White, line_buf);
                }
            }
        }

        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }

    return 0;
}
