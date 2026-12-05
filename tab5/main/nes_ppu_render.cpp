#include "nes_ppu_render.h"
#include "nes_rom_assets.h"
#include "nes_logo_data.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

static constexpr uint16_t TFT_BLACK = 0x0000;
static constexpr uint16_t TFT_WHITE = 0xFFFF;
static constexpr int BOTTLE_X = NES_STAGE_OX + 96; // tx = 12
static constexpr int BOTTLE_Y = 80;                // ty = 10

static inline void pset(uint16_t* fb, int x, int y, uint16_t c) {
    if ((unsigned)x < NES_NATIVE_W && (unsigned)y < NES_NATIVE_H) {
        fb[y * NES_NATIVE_W + x] = c;
    }
}

static void fill_rect(uint16_t* fb, int x, int y, int w, int h, uint16_t c) {
    int x0 = x < 0 ? 0 : x, x1 = (x + w) > NES_NATIVE_W ? NES_NATIVE_W : (x + w);
    int y0 = y < 0 ? 0 : y, y1 = (y + h) > NES_NATIVE_H ? NES_NATIVE_H : (y + h);
    for (int j = y0; j < y1; ++j) {
        uint16_t* p = &fb[j * NES_NATIVE_W + x0];
        for (int i = x0; i < x1; ++i) *p++ = c;
    }
}

static void draw_rect(uint16_t* fb, int x, int y, int w, int h, uint16_t c) {
    fill_rect(fb, x, y, w, 1, c);
    fill_rect(fb, x, y + h - 1, w, 1, c);
    fill_rect(fb, x, y, 1, h, c);
    fill_rect(fb, x + w - 1, y, 1, h, c);
}

static void ppu_draw_tile(uint16_t* fb, const uint8_t* chr_bank, uint8_t tid, int dx, int dy,
                          const uint16_t pal[4], bool transparent = true, bool flip_h = false, bool flip_v = false) {
    const uint8_t* t = &chr_bank[(int)tid * 16];
    for (int py = 0; py < 8; ++py) {
        int sy = flip_v ? (7 - py) : py;
        const uint8_t* row = &t[sy * 2];
        for (int px = 0; px < 8; ++px) {
            int sx = flip_h ? (7 - px) : px;
            uint8_t b = row[sx >> 2];
            uint8_t ci = (b >> (6 - ((sx & 3) * 2))) & 0x03;
            if (transparent && ci == 0) continue;
            pset(fb, dx + px, dy + py, pal[ci]);
        }
    }
}

static void ppu_render_nametable_16x9(uint16_t* fb, const uint8_t* nt, const uint8_t* chr_bank,
                                      const uint8_t* pal16, const uint8_t* attr_override = nullptr) {
    const uint8_t* attr_tbl = attr_override ? attr_override : &nt[960];
    uint16_t bg0 = NES_MASTER_PAL[pal16[0] & 63];
    // Exact ROM BG0 palette + exact ROM corner checkerboard tiles (nt[0], nt[1]) for 100% seamless 16:9 wings!
    uint16_t pal0[4] = {
        bg0,
        NES_MASTER_PAL[pal16[1] & 63],
        NES_MASTER_PAL[pal16[2] & 63],
        NES_MASTER_PAL[pal16[3] & 63],
    };
    uint8_t wing_even = nt[0];
    uint8_t wing_odd  = nt[1];
    for (int ty = 0; ty < 30; ++ty) {
        for (int tx = 0; tx < 4; ++tx) {
            uint8_t tl = ((tx + ty) & 1) ? wing_odd : wing_even;
            ppu_draw_tile(fb, chr_bank, tl, tx * 8, ty * 8, pal0, false);
            int rx = 36 + tx;
            uint8_t tr = ((rx + ty) & 1) ? wing_odd : wing_even;
            ppu_draw_tile(fb, chr_bank, tr, rx * 8, ty * 8, pal0, false);
        }
    }
    for (int ty = 0; ty < 30; ++ty) {
        for (int tx = 0; tx < 32; ++tx) {
            uint8_t tid = nt[ty * 32 + tx];
            uint8_t attr = attr_tbl[(ty / 4) * 8 + (tx / 4)];
            int shift = ((ty & 2) << 1) | (tx & 2);
            int pidx = (attr >> shift) & 3;
            uint16_t pal[4] = {
                bg0,
                NES_MASTER_PAL[pal16[pidx * 4 + 1] & 63],
                NES_MASTER_PAL[pal16[pidx * 4 + 2] & 63],
                NES_MASTER_PAL[pal16[pidx * 4 + 3] & 63],
            };
            ppu_draw_tile(fb, chr_bank, tid, NES_STAGE_OX + tx * 8, ty * 8, pal, false);
        }
    }
}

static void ppu_draw_metasprite(uint16_t* fb, const NesMetasprite& ms, int bx, int by, const uint16_t pal[4]) {
    for (int i = 0; i < ms.count; ++i) {
        const auto& e = ms.entries[i];
        ppu_draw_tile(fb, NES_CHR_BANK2, e.tile, bx + e.dx, by + e.dy, pal, true,
                      (e.attr & 0x40) != 0, (e.attr & 0x80) != 0);
    }
}

static void ppu_draw_cut_metasprite(uint16_t* fb, const NesMetasprite& ms, int bx, int by, const uint8_t pal32[32]) {
    for (int i = 0; i < ms.count; ++i) {
        const auto& e = ms.entries[i];
        const uint8_t* sp = &pal32[16 + (e.attr & 3) * 4];
        uint16_t p[4] = { 0, NES_MASTER_PAL[sp[1] & 0x3F], NES_MASTER_PAL[sp[2] & 0x3F], NES_MASTER_PAL[sp[3] & 0x3F] };
        ppu_draw_tile(fb, NES_CHR_BANK7, e.tile, bx + e.dx, by + e.dy, p, true,
                      (e.attr & 0x40) != 0, (e.attr & 0x80) != 0);
    }
}

// In NES CHR Bank 0, font glyphs have index 0 = letter stroke, index 1..3 = tile background!
static void ppu_draw_text(uint16_t* fb, int x, int y, const char* s, uint16_t fg, uint16_t bg_fill = 0, bool opaque = false) {
    while (*s) {
        char ch = *s++;
        int tid = -1;
        if (ch >= '0' && ch <= '9') tid = ch - '0';
        else if (ch >= 'A' && ch <= 'Z') tid = 10 + (ch - 'A');
        else if (ch >= 'a' && ch <= 'z') tid = 10 + (ch - 'a');
        if (tid >= 0) {
            const uint8_t* t = &NES_CHR_BANK0[tid * 16];
            for (int py = 0; py < 8; ++py) {
                const uint8_t* row = &t[py * 2];
                for (int px = 0; px < 8; ++px) {
                    uint8_t b = row[px >> 2];
                    uint8_t ci = (b >> (6 - ((px & 3) * 2))) & 0x03;
                    if (ci == 0) pset(fb, x + px, y + py, fg);
                    else if (opaque) pset(fb, x + px, y + py, bg_fill);
                }
            }
        } else if (opaque) {
            fill_rect(fb, x, y, 8, 8, bg_fill);
        }
        x += 8;
    }
}

static void ppu_draw_bottle_cell(uint16_t* fb, int px, int py, CellType type, PillColor color, uint32_t frame, bool ghost = false) {
    if (type == CELL_EMPTY || color >= 3) return;
    if (ghost) {
        static const uint16_t gcol[3] = { NES_MASTER_PAL[0x15], NES_MASTER_PAL[0x28], NES_MASTER_PAL[0x21] };
        uint16_t gc = gcol[color];
        for (int i = 1; i <= 6; i += 2) {
            pset(fb, px + i, py + 1, gc); pset(fb, px + i, py + 6, gc);
            pset(fb, px + 1, py + i, gc); pset(fb, px + 6, py + i, gc);
        }
        return;
    }

    int anim = (frame >> 3) & 1; // exact NES sub_89D9 ($43 & $08 = every 8 frames)
    if (type == CELL_VIRUS) {
        if (color == COLOR_BLUE) {
            static const uint16_t p[4] = { 0, NES_MASTER_PAL[0x21], NES_MASTER_PAL[0x11], NES_MASTER_PAL[0x30] };
            ppu_draw_tile(fb, NES_CHR_BANK2, anim ? 0xE0 : 0xD0, px, py, p, true);
        } else if (color == COLOR_YELLOW) {
            static const uint16_t p[4] = { 0, NES_MASTER_PAL[0x27], NES_MASTER_PAL[0x28], NES_MASTER_PAL[0x30] };
            ppu_draw_tile(fb, NES_CHR_BANK2, anim ? 0xE1 : 0xD1, px, py, p, true);
        } else {
            static const uint16_t p[4] = { 0, NES_MASTER_PAL[0x30], NES_MASTER_PAL[0x05], NES_MASTER_PAL[0x15] };
            ppu_draw_tile(fb, NES_CHR_BANK2, anim ? 0xE2 : 0xD2, px, py, p, true);
        }
        return;
    }

    uint8_t tid = 0x82;
    if (type == CELL_PILL_TOP)         tid = 0x42;
    else if (type == CELL_PILL_BOTTOM) tid = 0x52;
    else if (type == CELL_PILL_LEFT)   tid = 0x62;
    else if (type == CELL_PILL_RIGHT)  tid = 0x72;
    else if (type == CELL_CLEARING)    tid = 0xB2;

    static const uint16_t P_RED[4] = { 0, NES_MASTER_PAL[0x30], NES_MASTER_PAL[0x05], NES_MASTER_PAL[0x15] };
    static const uint16_t P_YEL[4] = { 0, NES_MASTER_PAL[0x30], NES_MASTER_PAL[0x27], NES_MASTER_PAL[0x28] };
    static const uint16_t P_BLU[4] = { 0, NES_MASTER_PAL[0x30], NES_MASTER_PAL[0x11], NES_MASTER_PAL[0x21] };
    const uint16_t* pal = (color == COLOR_RED) ? P_RED : (color == COLOR_YELLOW ? P_YEL : P_BLU);
    ppu_draw_tile(fb, NES_CHR_BANK2, tid, px, py, pal, true);
}

// Exact NES 1P Sprite Palettes from NES_PAL_1P[16..31]:
// SP0: Dr. Mario, SP1: Red big virus (yellow eyes, red body), SP3: Yellow & Blue big viruses
static const uint16_t PAL_DRMARIO[4]    = { 0, NES_MASTER_PAL[0x37], NES_MASTER_PAL[0x30], NES_MASTER_PAL[0x18] };
static const uint16_t PAL_BIG_YELLOW[4] = { 0, NES_MASTER_PAL[0x28], NES_MASTER_PAL[0x21], NES_MASTER_PAL[0x0F] };
static const uint16_t PAL_BIG_BLUE[4]   = { 0, NES_MASTER_PAL[0x28], NES_MASTER_PAL[0x21], NES_MASTER_PAL[0x0F] };
static const uint16_t PAL_BIG_RED[4]    = { 0, NES_MASTER_PAL[0x28], NES_MASTER_PAL[0x15], NES_MASTER_PAL[0x0F] };

static void draw_big_virus_ms(uint16_t* fb, int x, int y, PillColor col, uint32_t frame, int anim_idx, int vstate) {
    if (vstate == 4) return;
    if (vstate == 3) {
        // Exact NES vanish poof metasprite ($33 = NES_MS_51)
        const uint16_t* pal = (col == COLOR_YELLOW) ? PAL_BIG_YELLOW
                            : ((col == COLOR_BLUE) ? PAL_BIG_BLUE : PAL_BIG_RED);
        ppu_draw_metasprite(fb, NES_MS_51, x, y, pal);
        return;
    }
    static const int DANCE_SEQ[4] = { 0, 1, 0, 2 };
    bool laughing = (vstate == 5);
    bool shocked  = (vstate == 1 || vstate == 2);
    // Exact NES: state 1 (bounce) holds shocked frame 0; state 2 toggles every 4 frames ($43 & 4)
    int step = shocked ? (vstate == 1 ? 0 : ((frame >> 2) & 1)) : DANCE_SEQ[anim_idx & 3];

    if (col == COLOR_RED) {
        // Exact NES $A26F (dance 35/36/37), $8B46 (shocked 44/45), $A11B (Game Over laugh 35/19 @ frame>>3)
        const NesMetasprite& ms = laughing
            ? (((frame >> 3) & 1) ? NES_MS_19 : NES_MS_35)
            : (shocked
                ? (step ? NES_MS_45 : NES_MS_44)
                : (step == 0 ? NES_MS_35 : (step == 1 ? NES_MS_36 : NES_MS_37)));
        ppu_draw_metasprite(fb, ms, x, y, PAL_BIG_RED);
    } else if (col == COLOR_BLUE) {
        // Exact NES $A273 (dance 38/39/40), $8BD5 (shocked 46/47), $A11D (Game Over laugh 38/21 @ frame>>2)
        const NesMetasprite& ms = laughing
            ? (((frame >> 2) & 1) ? NES_MS_21 : NES_MS_38)
            : (shocked
                ? (step ? NES_MS_47 : NES_MS_46)
                : (step == 0 ? NES_MS_38 : (step == 1 ? NES_MS_39 : NES_MS_40)));
        ppu_draw_metasprite(fb, ms, x, y, PAL_BIG_BLUE);
    } else {
        // Exact NES $A277 (dance 41/42/43), $8AB7 (shocked 48/49), $A119 (Game Over laugh 41/20 @ frame>>2)
        const NesMetasprite& ms = laughing
            ? (((frame >> 2) & 1) ? NES_MS_20 : NES_MS_41)
            : (shocked
                ? (step ? NES_MS_49 : NES_MS_48)
                : (step == 0 ? NES_MS_41 : (step == 1 ? NES_MS_42 : NES_MS_43)));
        ppu_draw_metasprite(fb, ms, x, y, PAL_BIG_YELLOW);
    }
}

static void draw_nes_heart(uint16_t* fb, int x, int y, uint16_t col) {
    static const uint8_t HEART[7] = { 0x6C, 0xFE, 0xFE, 0xFE, 0x7C, 0x38, 0x10 };
    for (int r = 0; r < 7; ++r)
        for (int c = 0; c < 8; ++c)
            if (HEART[r] & (0x80 >> c)) pset(fb, x + c, y + r, col);
}

static void draw_arrow_down(uint16_t* fb, int x, int y, uint16_t col) {
    fill_rect(fb, x - 3, y, 7, 1, col);
    fill_rect(fb, x - 2, y + 1, 5, 1, col);
    fill_rect(fb, x - 1, y + 2, 3, 1, col);
    pset(fb, x, y + 3, col);
}

static void draw_arrow_up(uint16_t* fb, int x, int y, uint16_t col) {
    pset(fb, x, y, col);
    fill_rect(fb, x - 1, y + 1, 3, 1, col);
    fill_rect(fb, x - 2, y + 2, 5, 1, col);
    fill_rect(fb, x - 3, y + 3, 7, 1, col);
}

static void draw_crown(uint16_t* fb, int x, int y, uint16_t col) {
    static const uint8_t CROWN[7] = { 0x82, 0xC6, 0xEE, 0xFE, 0xFE, 0x7C, 0x00 };
    for (int r = 0; r < 7; ++r)
        for (int c = 0; c < 8; ++c)
            if (CROWN[r] & (0x80 >> c)) pset(fb, x + c, y + r, col);
}

static void draw_bottle_contents(uint16_t* fb, const DrMarioGame& game, int bx, int by) {
    for (int r = 0; r < BOARD_H; ++r) {
        for (int c = 0; c < BOARD_W; ++c) {
            if (game.board[r][c].type != CELL_EMPTY) {
                int dy = 0;
                if (game.land_bounce_timer > 0 && game.board[r][c].type != CELL_CLEARING &&
                    ((r == game.land_bounce_r[0] && c == game.land_bounce_c[0]) ||
                     (r == game.land_bounce_r[1] && c == game.land_bounce_c[1]))) {
                    dy = 1;
                }
                ppu_draw_bottle_cell(fb, bx + c * 8, by + r * 8 + dy,
                                     game.board[r][c].type, game.board[r][c].color, game.frame_count);
            }
        }
    }
    if (game.state == STATE_PLAYING || game.state == STATE_PAUSED) {
        int gy = game.get_ghost_y();
        if (gy > game.active.y) {
            if (!game.active.vertical) {
                ppu_draw_bottle_cell(fb, bx + game.active.x * 8,       by + gy * 8, CELL_PILL_LEFT,  game.active.c1, game.frame_count, true);
                ppu_draw_bottle_cell(fb, bx + (game.active.x + 1) * 8, by + gy * 8, CELL_PILL_RIGHT, game.active.c2, game.frame_count, true);
            } else {
                ppu_draw_bottle_cell(fb, bx + game.active.x * 8, by + gy * 8, CELL_PILL_BOTTOM, game.active.c1, game.frame_count, true);
                if (gy - 1 >= 0) ppu_draw_bottle_cell(fb, bx + game.active.x * 8, by + (gy - 1) * 8, CELL_PILL_TOP, game.active.c2, game.frame_count, true);
            }
        }
        if (!game.active.vertical) {
            ppu_draw_bottle_cell(fb, bx + game.active.x * 8,       by + game.active.y * 8 + 1, CELL_PILL_LEFT,  game.active.c1, game.frame_count);
            ppu_draw_bottle_cell(fb, bx + (game.active.x + 1) * 8, by + game.active.y * 8 + 1, CELL_PILL_RIGHT, game.active.c2, game.frame_count);
        } else {
            ppu_draw_bottle_cell(fb, bx + game.active.x * 8, by + game.active.y * 8 + 1, CELL_PILL_BOTTOM, game.active.c1, game.frame_count);
            if (game.active.y - 1 >= 0) ppu_draw_bottle_cell(fb, bx + game.active.x * 8, by + (game.active.y - 1) * 8 + 1, CELL_PILL_TOP, game.active.c2, game.frame_count);
        }
    }
}

void NesPpuRenderer::render(uint16_t* fb, const DrMarioGame& game, int opt_row,
                            int num_players, int p2_level, SpeedSetting p2_speed, int p2_opt_row) {
    const int ox = NES_STAGE_OX;

    if (game.state == STATE_TITLE) {
        // 100% exact original NES Title Screen directly from ROM ($B936 + CHR Bank 3 + $A5A9)!
        // Zero hardcoded text/copyright — everything comes straight from the extracted ROM nametable.
        ppu_render_nametable_16x9(fb, NES_NT_TITLE, NES_CHR_BANK3, NES_PAL_TITLE_BG);

        // Exact NES Title Screen sprites ($8BF5..$8C37):
        // Left: Dr. Mario ($2C,$A7 = 44,167) MS $48 (72) + animated $49/$4A (73/74)
        // Right: Blue big virus ($C0,$B0 = 192,176) dancing at 12f/beat ($067E = 0x0B)
        int title_anim = (int)((game.frame_count / 12) & 3);
        ppu_draw_metasprite(fb, NES_MS_72, ox + 44, 167, PAL_DRMARIO);
        ppu_draw_metasprite(fb, (title_anim & 1) ? NES_MS_74 : NES_MS_73, ox + 44, 167, PAL_DRMARIO);
        draw_big_virus_ms(fb, ox + 192, 176, COLOR_BLUE, game.frame_count, title_anim, 0);

        // Exact NES Title 1P/2P heart cursor ($98EF: X=0x45=69, Y=$A281+1 = 168/184, MS $21 = tile 0x29 SP1)
        ppu_draw_tile(fb, NES_CHR_BANK2, 0x29, ox + 69, num_players == 2 ? 184 : 168, PAL_BIG_RED, true);
        return;
    }

    if (game.state == STATE_INTERMISSION) {
        // 100% Authentic NES Intermission & Level 20 Ending directly from ROM:
        //   BG: NES_NT_CUTSCENE ($CA74) + NES_CHR_BANK6 (giant tree on hill + cinema border)
        //   Sprites: NES_CHR_BANK7 + NES_MS_52..55 (UFO + lights + beam) & NES_MS_56..71 (8 creatures)
        //   Palettes: NES_PAL_CUT_DAY ($A615), NES_PAL_CUT_NIGHT ($A639), NES_PAL_CUT_END ($A695)
        const int t = game.intermission_timer;
        const int stg = game.intermission_stage;
        const bool is_hi = (game.speed == SPEED_HI);
        const bool is_ufo_ending = (stg >= 20 && is_hi);

        // Select exact ROM palette (night sky during HI Level 20 UFO abduction, twilight on ending, daytime on others)
        const uint8_t* pal32 = NES_PAL_CUT_DAY;
        if (is_ufo_ending) {
            bool lightning = (t >= 30 && t < 50 && ((t >> 2) & 1) == 0);
            pal32 = lightning ? NES_PAL_CUT_END : ((t < 330) ? NES_PAL_CUT_NIGHT : NES_PAL_CUT_END);
        } else if (stg >= 20) {
            pal32 = NES_PAL_CUT_END;
        }

        // Fill widescreen side wings with matching outer border color, then render exact NES $CA74 nametable
        uint16_t wing_col = NES_MASTER_PAL[pal32[0] & 0x3F];
        fill_rect(fb, 0, 0, NES_NATIVE_W, NES_NATIVE_H, wing_col);
        for (int ty = 0; ty < 30; ++ty) {
            for (int tx = 0; tx < 32; ++tx) {
                uint8_t tid = NES_NT_CUTSCENE[ty * 32 + tx];
                uint8_t ab  = NES_NT_CUTSCENE[960 + (ty / 4) * 8 + (tx / 4)];
                int shift = ((ty & 2) ? 4 : 0) + ((tx & 2) ? 2 : 0);
                int pid = (ab >> shift) & 3;
                uint16_t p[4] = {
                    NES_MASTER_PAL[pal32[0] & 0x3F],
                    NES_MASTER_PAL[pal32[pid * 4 + 1] & 0x3F],
                    NES_MASTER_PAL[pal32[pid * 4 + 2] & 0x3F],
                    NES_MASTER_PAL[pal32[pid * 4 + 3] & 0x3F],
                };
                ppu_draw_tile(fb, NES_CHR_BANK6, tid, ox + tx * 8, ty * 8, p, false);
            }
        }
        // Extend the black cinema frame cleanly to left/right edges on 16:9
        fill_rect(fb, 0, 0, ox, NES_NATIVE_H, TFT_BLACK);
        fill_rect(fb, ox + 256, 0, NES_NATIVE_W - (ox + 256), NES_NATIVE_H, TFT_BLACK);

        // 3 little viruses perched right on top of the giant tree canopy (CHR Bank 7 tiles 0x00/0x01/0x10)
        const uint8_t* vsp2 = &pal32[16 + 2 * 4]; // Yellow/Red/Black
        const uint8_t* vsp0 = &pal32[16 + 0 * 4]; // Cyan-blue/Red
        uint16_t vpal_yr[4] = { 0, NES_MASTER_PAL[vsp2[1] & 0x3F], NES_MASTER_PAL[vsp2[2] & 0x3F], NES_MASTER_PAL[vsp2[3] & 0x3F] };
        uint16_t vpal_bl[4] = { 0, NES_MASTER_PAL[0x21], NES_MASTER_PAL[vsp0[2] & 0x3F], NES_MASTER_PAL[0x0F] };
        int hop = ((game.frame_count >> 3) & 1) ? -2 : 0;
        int vir_y = 130 + hop;
        bool vir_vis = true;
        if (is_ufo_ending) {
            if (t >= 165 && t < 270) vir_y = 130 - ((t - 165) * 62) / 105;
            if (t >= 270) vir_vis = false;
        }
        if (vir_vis) {
            // Draw the 3 perched viruses right on the tree crown (X = ox+104, ox+120, ox+136)
            ppu_draw_tile(fb, NES_CHR_BANK7, 0x00, ox + 104, vir_y,     vpal_yr, true);
            ppu_draw_tile(fb, NES_CHR_BANK7, 0x01, ox + 120, vir_y - 2, vpal_yr, true);
            ppu_draw_tile(fb, NES_CHR_BANK7, 0x00, ox + 136, vir_y,     vpal_bl, true);
        }

        // Exact ROM creature table ($A012[speed*32 + level+1] -> MS 56..71)
        static const NesMetasprite* const CREATURE_MS[9][2] = {
            { nullptr, nullptr },
            { &NES_MS_56, &NES_MS_57 }, // 1: HI Lvl 10
            { &NES_MS_58, &NES_MS_59 }, // 2: HI Lvl 5
            { &NES_MS_60, &NES_MS_61 }, // 3
            { &NES_MS_62, &NES_MS_63 }, // 4: HI Lvl 15
            { &NES_MS_64, &NES_MS_65 }, // 5: MED Lvl 10
            { &NES_MS_66, &NES_MS_67 }, // 6: MED Lvl 15
            { &NES_MS_68, &NES_MS_69 }, // 7: MED Lvl 5
            { &NES_MS_70, &NES_MS_71 }, // 8: MED Lvl 20
        };
        static const int CREATURE_START_X[9] = { 0, 224, 16, 224, 16, 224, 224, 16, 16 };
        static const int CREATURE_DX[9]      = { 0, -1,   1,  -1,  1,  -1,  -2,  1,  1 };
        static const int CREATURE_ANIM_SH[9] = { 0,  2,   4,   3,  3,   3,   2,  3,  3 };

        int cid = 0;
        if (!is_hi) {
            if (stg == 5) cid = 7;
            else if (stg == 10) cid = 5;
            else if (stg == 15) cid = 6;
            else if (stg >= 20) cid = 8;
        } else {
            if (stg == 5) cid = 2;
            else if (stg == 10) cid = 1;
            else if (stg == 15) cid = 4;
            else cid = 0; // HI Level 20 = Giant UFO!
        }

        if (cid > 0) {
            int cx = CREATURE_START_X[cid] + (t / 2) * CREATURE_DX[cid];
            int cy = 64;
            if (cx >= 8 && cx <= 232) {
                int af = (game.frame_count >> CREATURE_ANIM_SH[cid]) & 1;
                ppu_draw_cut_metasprite(fb, *CREATURE_MS[cid][af], ox + cx, cy, pal32);
            }
        }

        if (is_ufo_ending) {
            // Exact NES HI Level 20 Giant UFO Abduction ($B583..$B5D5): MS 52 (UFO) + 53/54 (lights) + 55 (beam)
            int ufo_x = 240, ufo_y = 44;
            bool beam_on = false;
            if (t < 110) {
                ufo_x = 236 - (t * 140) / 110;
            } else if (t < 290) {
                ufo_x = 96;
                ufo_y = (t < 145) ? (44 + ((t - 110) * 16) / 35) : 60;
                beam_on = (t >= 150 && t < 270);
            } else {
                ufo_x = 96 - (t - 290) * 2;
                ufo_y = 60 - (t - 290) / 2;
            }
            if (ufo_x > -48 && ufo_x < 256) {
                if (beam_on && (game.frame_count & 1)) {
                    ppu_draw_cut_metasprite(fb, NES_MS_55, ox + ufo_x, ufo_y, pal32);
                }
                ppu_draw_cut_metasprite(fb, NES_MS_52, ox + ufo_x, ufo_y, pal32);
                ppu_draw_cut_metasprite(fb, ((game.frame_count >> 2) & 1) ? NES_MS_54 : NES_MS_53, ox + ufo_x, ufo_y, pal32);
            }
        }

        // Level 20 Ending: Falling NES stars/confetti ($B36C) + Ending text
        if (stg >= 20) {
            if (!is_ufo_ending || t >= 310) {
                static const uint8_t CONF_PAL[4] = { 0x15, 0x28, 0x21, 0x30 };
                for (int i = 0; i < 36; ++i) {
                    int sx = ox + 24 + ((i * 29 + ((t + i * 5) >> 2)) % 208);
                    int sy = 24 + ((i * 19 + t) % 180);
                    fill_rect(fb, sx, sy, 2, 2, NES_MASTER_PAL[CONF_PAL[i & 3]]);
                }
                ppu_draw_text(fb, ox + 68, 36, "CONGRATULATIONS", NES_MASTER_PAL[0x30], TFT_BLACK, false);
                ppu_draw_text(fb, ox + 44, 206, "THANK YOU FOR PLAYING", NES_MASTER_PAL[0x30], TFT_BLACK, false);
                if (((game.frame_count >> 4) & 1) == 0) {
                    ppu_draw_text(fb, ox + 84, 220, "PRESS START", NES_MASTER_PAL[0x28], TFT_BLACK, false);
                }
            }
        }
        return;
    }

    if (game.state == STATE_OPTIONS) {
        // Build expanded Options nametable (bottle outer border extended 1 tile row down to ty=27 for arrow!)
        uint8_t nt_exp[1024];
        memcpy(nt_exp, num_players == 2 ? NES_NT_OPT_2P : NES_NT_OPT, 1024);
        // Move bottom bottle rim from ty=26 -> ty=27, extend side walls (0x49/0x4B) + black interior at ty=26
        nt_exp[27 * 32 + 3]  = 0x59;
        nt_exp[27 * 32 + 28] = 0x5B;
        nt_exp[26 * 32 + 3]  = 0x49;
        nt_exp[26 * 32 + 28] = 0x4B;
        for (int tx = 4; tx <= 27; ++tx) {
            nt_exp[27 * 32 + tx] = 0x5A;
            nt_exp[26 * 32 + tx] = 0xFF;
        }

        if (opt_row >= 3) {
            // Options Page 2: clear bottle interior (ty=6..26, tx=4..27) and show SOUND SOURCE (NES / SNES)
            for (int ty = 6; ty <= 26; ++ty)
                for (int tx = 4; tx <= 27; ++tx)
                    nt_exp[ty * 32 + tx] = 0xFF;

            ppu_render_nametable_16x9(fb, nt_exp, NES_CHR_BANK5, NES_PAL_OPT_BG, NES_ATTR_OPT_R2);

            // Blinking UP arrow at top of Page 2 indicating Page 1 above
            if ((game.frame_count / 16) & 1) {
                draw_arrow_up(fb, ox + 128, 56, NES_MASTER_PAL[0x27]);
            }

            ppu_draw_text(fb, ox + 80, 96, "SOUND SOURCE", NES_MASTER_PAL[0x27]);
            bool is_snes = (game.audio_style == STYLE_SNES);
            ppu_draw_text(fb, ox + 76,  132, "NES",  !is_snes ? NES_MASTER_PAL[0x30] : NES_MASTER_PAL[0x17]);
            ppu_draw_text(fb, ox + 148, 132, "SNES",  is_snes ? NES_MASTER_PAL[0x30] : NES_MASTER_PAL[0x17]);
            draw_rect(fb, ox + (is_snes ? 142 : 70), 128, is_snes ? 44 : 36, 15, NES_MASTER_PAL[0x27]);
            return;
        }

        // Options Page 1: authentic NES Options Screen ($BD97 / $BD97+$A284) + blinking DOWN arrow!
        const uint8_t* attr = (opt_row == 0) ? NES_ATTR_OPT_R0 : (opt_row == 1 ? NES_ATTR_OPT_R1 : NES_ATTR_OPT_R2);
        ppu_render_nametable_16x9(fb, nt_exp, NES_CHR_BANK5, NES_PAL_OPT_BG, attr);

        // Row 0: P1 VIRUS LEVEL slider arrow + numeric readout in green box
        draw_arrow_down(fb, ox + 88 + game.level * 4, 82, opt_row == 0 ? NES_MASTER_PAL[0x27] : NES_MASTER_PAL[0x30]);
        char lbuf[8];
        snprintf(lbuf, sizeof(lbuf), "%02d", game.level);
        ppu_draw_text(fb, ox + 184, 80, lbuf, NES_MASTER_PAL[0x30], TFT_BLACK, true);

        // Row 1: P1 SPEED arrow (LOW / MED / HI)
        static const int spd_cx[3] = { 98, 138, 174 };
        draw_arrow_down(fb, ox + spd_cx[game.speed], 138, opt_row == 1 ? NES_MASTER_PAL[0x27] : NES_MASTER_PAL[0x30]);

        if (num_players == 2) {
            int p2l = p2_level < 0 ? 0 : (p2_level > 20 ? 20 : p2_level);
            draw_arrow_up(fb, ox + 88 + p2l * 4, 102, p2_opt_row == 0 ? NES_MASTER_PAL[0x2C] : NES_MASTER_PAL[0x30]);
            snprintf(lbuf, sizeof(lbuf), "%02d", p2l);
            ppu_draw_text(fb, ox + 184, 104, lbuf, NES_MASTER_PAL[0x30], TFT_BLACK, true);
            draw_arrow_up(fb, ox + spd_cx[p2_speed], 155, p2_opt_row == 1 ? NES_MASTER_PAL[0x2C] : NES_MASTER_PAL[0x30]);
        }

        // Row 2: MUSIC TYPE selector box (FEVER / CHILL / OFF)
        static const int mus_x[3] = { 60, 116, 172 };
        static const int mus_w[3] = { 48, 48, 32 };
        draw_rect(fb, ox + mus_x[game.music_track], 189, mus_w[game.music_track], 13,
                  opt_row == 2 ? NES_MASTER_PAL[0x27] : NES_MASTER_PAL[0x17]);

        // Blinking DOWN arrow inside the expanded bottom of the bottle indicating Page 2 (SOUND NES/SNES)!
        if ((game.frame_count / 16) & 1) {
            draw_arrow_down(fb, ox + 128, 208, NES_MASTER_PAL[0x27]);
        }
        return;
    }

    // Gameplay screen: exact original 1P nametable with authentic NES per-level checkerboard color!
    static const uint8_t LEVEL_BG_TINT[4] = { 0x0C, 0x13, 0x02, 0x0A }; // Teal, Purple, Blue, Green
    uint8_t bg_tint = LEVEL_BG_TINT[game.level & 3];
    uint8_t pal_1p_dyn[16];
    memcpy(pal_1p_dyn, NES_PAL_1P, 16);
    pal_1p_dyn[3]  = bg_tint; // BG0 checkerboard dark color
    pal_1p_dyn[7]  = bg_tint; // BG1 clipboard border shadow
    pal_1p_dyn[15] = bg_tint; // BG3 magnifying glass border shadow
    if ((game.level & 3) == 1) {
        // Level 1 Purple theme (exact match to NES screenshot: $13 purple + $2C cyan bottle!)
        pal_1p_dyn[1] = 0x2C;
        pal_1p_dyn[2] = 0x13;
    }

    ppu_render_nametable_16x9(fb, NES_NT_1P, NES_CHR_BANK0, pal_1p_dyn);

    uint16_t clip_bg = NES_MASTER_PAL[0x32];
    char buf[16];
    snprintf(buf, sizeof(buf), "%07lu", (unsigned long)game.top_score);
    ppu_draw_text(fb, ox + 16, 64, buf, TFT_BLACK, clip_bg, true);
    snprintf(buf, sizeof(buf), "%07lu", (unsigned long)game.score);
    ppu_draw_text(fb, ox + 16, 88, buf, TFT_BLACK, clip_bg, true);
    snprintf(buf, sizeof(buf), "%02d", game.level);
    ppu_draw_text(fb, ox + 216, 152, buf, TFT_BLACK, clip_bg, true);
    ppu_draw_text(fb, ox + 208, 176, game.speed == SPEED_LOW ? "LOW" : (game.speed == SPEED_MED ? "MED" : "HI "), TFT_BLACK, clip_bg, true);
    snprintf(buf, sizeof(buf), "%02d", game.virus_count);
    ppu_draw_text(fb, ox + 216, 200, buf, TFT_BLACK, clip_bg, true);

    // Magnifying glass 3-frame dancing / 16px jumping ($A24B) / 2-frame shocked / Game Over laughing ($8C38)
    for (int col = 0; col < 3; ++col) {
        if (game.state != STATE_GAME_OVER && game.big_virus_state[col] >= 4) continue;
        int vx = 0, vy = 0;
        game.get_big_virus_pos(col, vx, vy);
        int vstate = (game.state == STATE_GAME_OVER) ? 5 : game.big_virus_state[col];
        int anim_i = game.big_virus_anim;
        draw_big_virus_ms(fb, ox + vx, vy, (PillColor)col, game.frame_count, anim_i, vstate);
    }

    // Dr. Mario lab window metasprite ($89C6: X=192, Y=75, pose $7E = 0/1/2; Game Over $87CC = $32)
    // On 1P Stage Clear, original NES keeps Dr. Mario standing (NES_MS_10).
    const NesMetasprite* dr_ms = &NES_MS_10;
    if (game.state == STATE_GAME_OVER) {
        dr_ms = &NES_MS_50;
    } else if (game.state == STATE_THROWING) {
        dr_ms = (game.dr_pose == 1) ? &NES_MS_11 : ((game.dr_pose == 2) ? &NES_MS_12 : &NES_MS_10);
    }
    ppu_draw_metasprite(fb, *dr_ms, ox + 192, 75, PAL_DRMARIO);

    // Next capsule held in Dr. Mario's hand ($A41B[0]=190, $A435[0]+1=70)
    // Kept visible on Stage Clear (standing pose); hidden only on Game Over (shocked hands raised)
    if ((game.state != STATE_THROWING || game.dr_pose == 0) &&
        game.state != STATE_GAME_OVER) {
        if (game.state != STATE_THROWING || game.throw_idx >= 23) {
            ppu_draw_bottle_cell(fb, ox + 190, 70, CELL_PILL_LEFT,  game.next_c1, game.frame_count);
            ppu_draw_bottle_cell(fb, ox + 198, 70, CELL_PILL_RIGHT, game.next_c2, game.frame_count);
        }
    }

    // Bottle cells
    for (int r = 0; r < BOARD_H; ++r) {
        for (int c = 0; c < BOARD_W; ++c) {
            if (game.board[r][c].type != CELL_EMPTY) {
                int dy = 0;
                if (game.land_bounce_timer > 0 && game.board[r][c].type != CELL_CLEARING &&
                    ((r == game.land_bounce_r[0] && c == game.land_bounce_c[0]) ||
                     (r == game.land_bounce_r[1] && c == game.land_bounce_c[1]))) {
                    dy = 1; // 3-frame Hard Drop +1px press before snapping up to grid
                }
                ppu_draw_bottle_cell(fb, BOTTLE_X + c * 8, BOTTLE_Y + r * 8 + dy,
                                     game.board[r][c].type, game.board[r][c].color, game.frame_count);
            }
        }
    }

    // Ghost projection + active capsule
    if (game.state == STATE_PLAYING || game.state == STATE_PAUSED) {
        int gy = game.get_ghost_y();
        if (gy > game.active.y) {
            if (!game.active.vertical) {
                ppu_draw_bottle_cell(fb, BOTTLE_X + game.active.x * 8,       BOTTLE_Y + gy * 8, CELL_PILL_LEFT,  game.active.c1, game.frame_count, true);
                ppu_draw_bottle_cell(fb, BOTTLE_X + (game.active.x + 1) * 8, BOTTLE_Y + gy * 8, CELL_PILL_RIGHT, game.active.c2, game.frame_count, true);
            } else {
                ppu_draw_bottle_cell(fb, BOTTLE_X + game.active.x * 8, BOTTLE_Y + gy * 8, CELL_PILL_BOTTOM, game.active.c1, game.frame_count, true);
                if (gy - 1 >= 0) ppu_draw_bottle_cell(fb, BOTTLE_X + game.active.x * 8, BOTTLE_Y + (gy - 1) * 8, CELL_PILL_TOP, game.active.c2, game.frame_count, true);
            }
        }
        // Exact NES 2C02 PPU OAM Y+1 hardware quirk ($8752 A49E writes 80+row*8 to OAM,
        // which NES PPU renders 1 scanline lower -> active capsule sits 1px lower while falling
        // and snaps UP 1px when locked into background Nametable by sub_8F62!)
        if (!game.active.vertical) {
            ppu_draw_bottle_cell(fb, BOTTLE_X + game.active.x * 8,       BOTTLE_Y + game.active.y * 8 + 1, CELL_PILL_LEFT,  game.active.c1, game.frame_count);
            ppu_draw_bottle_cell(fb, BOTTLE_X + (game.active.x + 1) * 8, BOTTLE_Y + game.active.y * 8 + 1, CELL_PILL_RIGHT, game.active.c2, game.frame_count);
        } else {
            ppu_draw_bottle_cell(fb, BOTTLE_X + game.active.x * 8, BOTTLE_Y + game.active.y * 8 + 1, CELL_PILL_BOTTOM, game.active.c1, game.frame_count);
            if (game.active.y - 1 >= 0) ppu_draw_bottle_cell(fb, BOTTLE_X + game.active.x * 8, BOTTLE_Y + (game.active.y - 1) * 8 + 1, CELL_PILL_TOP, game.active.c2, game.frame_count);
        }
    } else if (game.state == STATE_THROWING) {
        // Exact NES capsule throw arc ($9FA1 + $88C1 + $A41B/$A435)
        int tx = 0, ty = 0;
        game.get_throw_pos(tx, ty);
        int cx = ox + tx;
        int cy = ty;
        switch (game.throw_rot & 3) {
            case 0:
                ppu_draw_bottle_cell(fb, cx,     cy, CELL_PILL_LEFT,  game.active.c1, game.frame_count);
                ppu_draw_bottle_cell(fb, cx + 8, cy, CELL_PILL_RIGHT, game.active.c2, game.frame_count);
                break;
            case 1:
                ppu_draw_bottle_cell(fb, cx, cy - 8, CELL_PILL_TOP,    game.active.c2, game.frame_count);
                ppu_draw_bottle_cell(fb, cx, cy,     CELL_PILL_BOTTOM, game.active.c1, game.frame_count);
                break;
            case 2:
                ppu_draw_bottle_cell(fb, cx,     cy, CELL_PILL_LEFT,  game.active.c2, game.frame_count);
                ppu_draw_bottle_cell(fb, cx + 8, cy, CELL_PILL_RIGHT, game.active.c1, game.frame_count);
                break;
            default:
                ppu_draw_bottle_cell(fb, cx, cy - 8, CELL_PILL_TOP,    game.active.c1, game.frame_count);
                ppu_draw_bottle_cell(fb, cx, cy,     CELL_PILL_BOTTOM, game.active.c2, game.frame_count);
                break;
        }
    }

    // Authentic NES Pause (plain black bottle + white PAUSE text, no yellow card!)
    if (game.state == STATE_PAUSED) {
        fill_rect(fb, BOTTLE_X, BOTTLE_Y, 64, 128, TFT_BLACK);
        ppu_draw_text(fb, BOTTLE_X + 12, BOTTLE_Y + 56, "PAUSE", TFT_WHITE, TFT_BLACK, true);
    }

    // Authentic NES Yellow-Card Overlay strictly inside the bottle for Stage Clear & Game Over
    if (game.state == STATE_STAGE_CLEAR || game.state == STATE_GAME_OVER) {
        int bx = BOTTLE_X + 1;
        int by = BOTTLE_Y + 8;
        int bw = 62, bh = 70;
        uint16_t mag  = NES_MASTER_PAL[0x15]; // Magenta outer frame
        uint16_t cyan = NES_MASTER_PAL[0x2C]; // Cyan inner rim
        uint16_t yel  = NES_MASTER_PAL[0x28]; // Solid NES yellow card fill

        // Clear bottle interior behind card & START prompt:
        // On Game Over, preserve row 0 (BOTTLE_Y..BOTTLE_Y+7) so the jammed capsule at the bottle neck stays visible!
        if (game.state == STATE_GAME_OVER) {
            fill_rect(fb, BOTTLE_X, BOTTLE_Y + 8, 64, 120, TFT_BLACK);
        } else {
            fill_rect(fb, BOTTLE_X, BOTTLE_Y, 64, 128, TFT_BLACK);
        }

        // Double-framed rounded NES card: 2px Magenta -> 1px Black -> 1px Cyan -> 1px Black -> Yellow fill
        fill_rect(fb, bx, by, bw, bh, mag);
        fill_rect(fb, bx + 2, by + 2, bw - 4, bh - 4, TFT_BLACK);
        fill_rect(fb, bx + 3, by + 3, bw - 6, bh - 6, cyan);
        fill_rect(fb, bx + 4, by + 4, bw - 8, bh - 8, TFT_BLACK);
        fill_rect(fb, bx + 5, by + 5, bw - 10, bh - 10, yel);

        if (game.state == STATE_STAGE_CLEAR) {
            ppu_draw_text(fb, bx + 5,  by + 14, "STAGE", TFT_BLACK, yel, true);
            ppu_draw_text(fb, bx + 13, by + 23, "CLEAR", TFT_BLACK, yel, true);
            ppu_draw_text(fb, bx + 7,  by + 40, "TRY",   TFT_BLACK, yel, true);
            ppu_draw_text(fb, bx + 21, by + 49, "NEXT",  TFT_BLACK, yel, true);
        } else {
            ppu_draw_text(fb, bx + 9,  by + 14, "GAME",  TFT_BLACK, yel, true);
            ppu_draw_text(fb, bx + 17, by + 23, "OVER",  TFT_BLACK, yel, true);
            ppu_draw_text(fb, bx + 7,  by + 40, "TRY",   TFT_BLACK, yel, true);
            ppu_draw_text(fb, bx + 13, by + 49, "AGAIN", TFT_BLACK, yel, true);
        }

        // White "START" at bottom of bottle — flashes every 8 frames (exact NES $9617/$9659!)
        if (((game.frame_count >> 3) & 1) == 0) {
            ppu_draw_text(fb, BOTTLE_X + 12, BOTTLE_Y + 114, "START", TFT_WHITE, TFT_BLACK, true);
        }
    }

    // Blinking "DEMO" badge during Title Screen Attract-Mode Demo
    if (game.demo_mode && ((game.frame_count >> 4) & 1) == 0) {
        ppu_draw_text(fb, ox + 16, 16, "DEMO", NES_MASTER_PAL[0x28], TFT_BLACK, true);
    }
}

void NesPpuRenderer::render_2p(uint16_t* fb, const DrMario2P& match) {
    const int ox = NES_STAGE_OX;
    const int P1_BX = ox + 32;  // exact NES $A715[2] = 32
    const int P2_BX = ox + 160; // exact NES $A715[3] = 160

    static const uint8_t LEVEL_BG_TINT[4] = { 0x0C, 0x13, 0x02, 0x0A };
    uint8_t bg_tint = LEVEL_BG_TINT[match.p[0].level & 3];
    uint8_t pal_2p_dyn[16];
    memcpy(pal_2p_dyn, NES_PAL_1P, 16);
    pal_2p_dyn[3] = bg_tint;
    pal_2p_dyn[7] = bg_tint;
    pal_2p_dyn[15] = bg_tint;

    // 100% authentic NES 2P Gameplay Nametable ($C613 + CHR Bank 0 + $A5F1)!
    ppu_render_nametable_16x9(fb, NES_NT_2P, NES_CHR_BANK0, pal_2p_dyn);

    // Exact NES 2P next capsules above each bottle ($8803=56, $8827=184, Y=$33+1=52)
    if (match.round_winner < 0) {
        ppu_draw_bottle_cell(fb, ox + 56,  52, CELL_PILL_LEFT,  match.p[0].next_c1, match.frame_count);
        ppu_draw_bottle_cell(fb, ox + 64,  52, CELL_PILL_RIGHT, match.p[0].next_c2, match.frame_count);
        ppu_draw_bottle_cell(fb, ox + 184, 52, CELL_PILL_LEFT,  match.p[1].next_c1, match.frame_count);
        ppu_draw_bottle_cell(fb, ox + 192, 52, CELL_PILL_RIGHT, match.p[1].next_c2, match.frame_count);
    }

    // Center HUD: P1/P2 Level, Crowns (0..3), and Virus Counts
    uint16_t clip_bg = NES_MASTER_PAL[0x32];
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d", match.p[0].level);
    ppu_draw_text(fb, ox + 104, 48, buf, TFT_BLACK, clip_bg, true);
    snprintf(buf, sizeof(buf), "%02d", match.p[1].level);
    ppu_draw_text(fb, ox + 136, 48, buf, TFT_BLACK, clip_bg, true);

    // Draw golden crowns (up to 3 per player)
    uint16_t crown_col = NES_MASTER_PAL[0x28];
    for (int i = 0; i < match.crowns[0] && i < 3; ++i)
        draw_crown(fb, ox + 104, 88 + i * 12, crown_col);
    for (int i = 0; i < match.crowns[1] && i < 3; ++i)
        draw_crown(fb, ox + 144, 88 + i * 12, crown_col);

    // Virus counts
    snprintf(buf, sizeof(buf), "%02d", match.p[0].virus_count);
    ppu_draw_text(fb, ox + 104, 184, buf, TFT_BLACK, clip_bg, true);
    snprintf(buf, sizeof(buf), "%02d", match.p[1].virus_count);
    ppu_draw_text(fb, ox + 136, 184, buf, TFT_BLACK, clip_bg, true);

    // Render both bottles (exact NES OAM Y+1 + Ghost + Hard Drop bounce!)
    draw_bottle_contents(fb, match.p[0], P1_BX, BOTTLE_Y);
    draw_bottle_contents(fb, match.p[1], P2_BX, BOTTLE_Y);

    // Pending garbage warning pips above bottle neck
    for (int pl = 0; pl < 2; ++pl) {
        if (match.p[pl].pending_garbage >= 2) {
            int gx = (pl == 0 ? P1_BX : P2_BX) + 8;
            for (int k = 0; k < match.p[pl].pending_garbage && k < 4; ++k) {
                ppu_draw_bottle_cell(fb, gx + k * 12, BOTTLE_Y - 12, CELL_PILL_SINGLE,
                                     match.p[pl].pending_garbage_colors[k], match.frame_count);
            }
        }
    }

    // Yellow-card overlay inside bottles on Pause or Round/Match End
    if (match.paused || match.round_winner >= 0) {
        uint16_t mag  = NES_MASTER_PAL[0x15];
        uint16_t cyan = NES_MASTER_PAL[0x2C];
        uint16_t yel  = NES_MASTER_PAL[0x28];
        for (int pl = 0; pl < 2; ++pl) {
            int bbase = (pl == 0) ? P1_BX : P2_BX;
            int bx = bbase + 1, by = BOTTLE_Y + 8, bw = 62, bh = 70;
            fill_rect(fb, bbase, BOTTLE_Y, 64, 128, TFT_BLACK);
            fill_rect(fb, bx, by, bw, bh, mag);
            fill_rect(fb, bx + 2, by + 2, bw - 4, bh - 4, TFT_BLACK);
            fill_rect(fb, bx + 3, by + 3, bw - 6, bh - 6, cyan);
            fill_rect(fb, bx + 4, by + 4, bw - 8, bh - 8, TFT_BLACK);
            fill_rect(fb, bx + 5, by + 5, bw - 10, bh - 10, yel);

            if (match.paused) {
                ppu_draw_text(fb, bx + 11, by + 28, "PAUSE", TFT_BLACK, yel, true);
            } else if (match.round_winner == 2) {
                ppu_draw_text(fb, bx + 15, by + 28, "DRAW", TFT_BLACK, yel, true);
            } else if (match.round_winner == pl) {
                ppu_draw_text(fb, bx + 17, by + 18, "WIN!", TFT_BLACK, yel, true);
                if (match.match_over) {
                    ppu_draw_text(fb, bx + 7, by + 40, "CHAMP", TFT_BLACK, yel, true);
                }
            } else {
                ppu_draw_text(fb, bx + 13, by + 28, "LOSE", TFT_BLACK, yel, true);
            }
            bool show_start = match.paused || (((match.frame_count >> 3) & 1) == 0);
            if (show_start) {
                ppu_draw_text(fb, bbase + 12, BOTTLE_Y + 114, "START", TFT_WHITE, TFT_BLACK, true);
            }
        }
    }
}

void NesPpuRenderer::render_tab5_options(uint16_t* fb, const Tab5OptionsView& opts) {
    // Clean NES-styled modal card centered over Title Screen (320x240 native)
    int x = 36, y = 26, w = 248, h = 188;
    uint16_t mag  = NES_MASTER_PAL[0x15];
    uint16_t cyan = NES_MASTER_PAL[0x2C];
    uint16_t yel  = NES_MASTER_PAL[0x28];
    uint16_t bg   = NES_MASTER_PAL[0x0F];
    uint16_t hi   = NES_MASTER_PAL[0x27];
    uint16_t dim  = NES_MASTER_PAL[0x10];

    fill_rect(fb, x, y, w, h, mag);
    fill_rect(fb, x + 2, y + 2, w - 4, h - 4, bg);
    fill_rect(fb, x + 4, y + 4, w - 8, h - 8, cyan);
    fill_rect(fb, x + 6, y + 6, w - 12, h - 12, bg);

    ppu_draw_text(fb, x + 64, y + 14, "TAB5 OPTIONS", yel);
    fill_rect(fb, x + 14, y + 26, w - 28, 1, cyan);

    char vbuf[24];
    const char* labels[5] = { "VOLUME", "BRIGHT", "ROTATE", "CHARGE", "AUDIO" };
    for (int r = 0; r < 5; ++r) {
        int ry = y + 36 + r * 22;
        bool sel = (opts.selected_row == r);
        uint16_t lc = sel ? hi : TFT_WHITE;
        if (sel) draw_nes_heart(fb, x + 14, ry, mag);
        ppu_draw_text(fb, x + 26, ry, labels[r], lc);

        if (r == 0) {
            snprintf(vbuf, sizeof(vbuf), "%3d", opts.volume_pct);
            ppu_draw_text(fb, x + 154, ry, "-", sel ? hi : dim);
            ppu_draw_text(fb, x + 170, ry, vbuf, lc);
            ppu_draw_text(fb, x + 214, ry, "+", sel ? hi : dim);
        } else if (r == 1) {
            snprintf(vbuf, sizeof(vbuf), "%3d", opts.bright_pct);
            ppu_draw_text(fb, x + 154, ry, "-", sel ? hi : dim);
            ppu_draw_text(fb, x + 170, ry, vbuf, lc);
            ppu_draw_text(fb, x + 214, ry, "+", sel ? hi : dim);
        } else if (r == 2) {
            ppu_draw_text(fb, x + 162, ry, opts.rotate_180 ? "180" : "  0", lc);
        } else if (r == 3) {
            ppu_draw_text(fb, x + 154, ry, opts.charging ? "500MA" : "  OFF", lc);
        } else if (r == 4) {
            const char* am = (opts.audio_out == 0) ? "AUTO" : (opts.audio_out == 1 ? "SPK " : "HP  ");
            ppu_draw_text(fb, x + 138, ry, am, lc);
            ppu_draw_text(fb, x + 186, ry, opts.hp_plugged ? "HP" : "SPK", cyan);
        }
    }

    fill_rect(fb, x + 14, y + 148, w - 28, 1, cyan);
    const char* usb_str = (opts.usb_gamepad && opts.usb_keyboard) ? "USB PAD KB"
                        : (opts.usb_gamepad ? "USB GAMEPAD"
                        : (opts.usb_keyboard ? "USB KEYBOARD" : "USB NONE"));
    ppu_draw_text(fb, x + 22, y + 156, usb_str, (opts.usb_gamepad || opts.usb_keyboard) ? yel : dim);
    ppu_draw_text(fb, x + 22, y + 170, "SELECT OR B TO EXIT", dim);
}
