#pragma once
#include <stdint.h>
#include "drmario_game.h"

// Native 320x240 (16:9 CRT-aspect) NES PPU Renderer
// Horizontal 4x, Vertical 3x -> EXACT 1280x720 (0px border!)
// Original 256x240 NES nametable sits centered at STAGE_OX = 32 (4 exact tiles).
static constexpr int NES_NATIVE_W = 320;
static constexpr int NES_NATIVE_H = 240;
static constexpr int NES_STAGE_OX = 32;

struct Tab5OptionsView {
    int  selected_row = 0;      // 0=VOL, 1=BRI, 2=ROT, 3=CHG, 4=AUDIO
    int  volume_pct   = 70;     // 0..100
    int  bright_pct   = 80;     // 10..100
    bool rotate_180   = true;   // true=180 (default), false=0
    bool charging     = true;   // 500mA battery charging
    int  audio_out    = 0;      // 0=AUTO, 1=SPK, 2=HP
    bool hp_plugged   = false;
    bool usb_gamepad  = false;
    bool usb_keyboard = false;
};

class NesPpuRenderer {
public:
    // Render 1P frame (Title, 1P/2P Options, 1P Gameplay) into a 320x240 RGB565 buffer.
    // num_players: 1 or 2; p2_level/p2_speed/p2_opt_row used on 2P Options screen.
    void render(uint16_t* fb, const DrMarioGame& game, int opt_row = 0,
                int num_players = 1, int p2_level = 0, SpeedSetting p2_speed = SPEED_MED, int p2_opt_row = 0);

    // Render authentic NES 2P VS Gameplay ($C613 nametable, P1 at X=32, P2 at X=160)
    void render_2p(uint16_t* fb, const DrMario2P& match);

    // Render Tab5 System Options overlay (opened by pressing SELECT on Title Screen)
    void render_tab5_options(uint16_t* fb, const Tab5OptionsView& opts);
};
