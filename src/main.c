#include <tamtypes.h>
#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <gsKit.h>
#include <dmaKit.h>
#include <libpad.h>
#include "cue_bin.h"

#define MAX_GAMES 64

static char padBuf[256] __attribute__((aligned(64)));
static Ps1DiscImage games[MAX_GAMES];
static int game_count = 0;
static int selected = 0;

void init_video(GSGLOBAL **gsGlobal) {
    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC, D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
    dmaKit_chan_init(DMA_CHANNEL_GIF);

    *gsGlobal = gsKit_init_global();
    (*gsGlobal)->PrimAlphaEnable = GS_SETTING_ON;
    gsKit_init_screen(*gsGlobal);
    gsKit_mode_switch(*gsGlobal, GS_ONESHOT);
}

void play_boot_splash(GSGLOBAL *gsGlobal) {
    u64 Black = GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x80, 0x00);
    // Animação simples de fade-in da abertura (60 frames)
    for (int frame = 0; frame <= 90; frame++) {
        u8 alpha = (frame < 60) ? (u8)((frame * 0x80) / 60) : 0x80;
        u64 Orange = GS_SETREG_RGBAQ(0xFF, 0x6A, 0x00, alpha, 0x00);
        u64 Blue   = GS_SETREG_RGBAQ(0x00, 0x55, 0xFF, alpha, 0x00);

        gsKit_clear(gsGlobal, Black);
        // Losango estilo PS1 clássico
        gsKit_prim_quad(gsGlobal,
            320.0f, 140.0f,
            380.0f, 220.0f,
            260.0f, 220.0f,
            320.0f, 300.0f,
            2, Orange);
        gsKit_prim_triangle(gsGlobal,
            320.0f, 140.0f,
            380.0f, 220.0f,
            320.0f, 220.0f,
            3, Blue);

        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }
}

void scan_directory(const char *base_path) {
    DIR *d = opendir(base_path);
    if (!d) return;

    struct dirent *dir;
    while ((dir = readdir(d)) != NULL && game_count < MAX_GAMES) {
        size_t len = strlen(dir->d_name);
        if (len > 4 && strcasecmp(dir->d_name + len - 4, ".cue") == 0) {
            char full_path[512];
            snprintf(full_path, sizeof(full_path), "%s%s", base_path, dir->d_name);
            if (ps1_parse_cue(full_path, &games[game_count]) == 0) {
                ps1_extract_game_id(&games[game_count]);
                game_count++;
            }
        }
    }
    closedir(d);
}

int main(int argc, char *argv[]) {
    SifInitRpc(0);

    GSGLOBAL *gsGlobal = NULL;
    init_video(&gsGlobal);

    // 1. Toca a abertura estilo PS1
    play_boot_splash(gsGlobal);

    // 2. Inicializa controle na Porta 0
    padInit(0);
    padPortOpen(0, 0, padBuf);

    // 3. Procura .cue no USB/MX4SIO (mass0:/PS1/) ou na pasta atual (host:)
    scan_directory("mass0:/PS1/");
    if (game_count == 0) {
        scan_directory("host:");
    }

    struct padButtonStatus buttons;
    u32 old_pad = 0;

    u64 BgColor   = GS_SETREG_RGBAQ(0x0D, 0x11, 0x17, 0x80, 0x00);
    u64 CardColor = GS_SETREG_RGBAQ(0x16, 0x1B, 0x22, 0x80, 0x00);
    u64 SelColor  = GS_SETREG_RGBAQ(0x1F, 0x6F, 0xEB, 0x80, 0x00);

    while (1) {
        if (padGetState(0, 0) == PAD_STATE_STABLE) {
            if (padRead(0, 0, &buttons) != 0) {
                u32 paddata = 0xFFFF ^ buttons.btns;
                u32 new_pad = paddata & ~old_pad;
                old_pad = paddata;

                if (game_count > 0) {
                    if (new_pad & PAD_DOWN) selected = (selected + 1) % game_count;
                    if (new_pad & PAD_UP)   selected = (selected - 1 + game_count) % game_count;
                }
            }
        }

        gsKit_clear(gsGlobal, BgColor);

        // Barra superior
        gsKit_prim_sprite(gsGlobal, 20, 20, 620, 60, 1, SelColor);

        // Lista visual dos jogos encontrados (.cue / .bin)
        int display_count = (game_count > 0) ? game_count : 1;
        for (int i = 0; i < display_count && i < 8; i++) {
            float y1 = 80.0f + (i * 42.0f);
            float y2 = y1 + 34.0f;
            u64 color = (game_count > 0 && i == selected) ? SelColor : CardColor;
            gsKit_prim_sprite(gsGlobal, 30, y1, 610, y2, 1, color);
        }

        gsKit_queue_exec(gsGlobal);
        gsKit_sync_flip(gsGlobal);
    }

    return 0;
}
