#include <M5Unified.h>
#include <nvs_flash.h>
#include <nvs.h>
#include <esp_timer.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <esp_cache.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lgfx/v1/platforms/esp32p4/Panel_DSI.hpp>

#include "drmario_game.h"
#include "drmario_audio.h"
#include "nes_ppu_render.h"
#include "board_power.hpp"
#include "usb_input.hpp"

static const char* TAG = "drmario_tab5";

static DrMarioGame    g_game;
static DrMario2P      g_2p;
static DrMarioAudio   g_audio;
static NesPpuRenderer g_ppu;
static uint32_t       g_saved_top_score = 10000;
static int            g_title_idle_frames = 0;
static int            g_blackout_frames   = 0;
static int            g_last_scene_key    = -1;
static int            g_opt_row     = 0;
static int            g_num_players = 1;
static int            g_p2_level    = 0;
static SpeedSetting   g_p2_speed    = SPEED_MED;
static int            g_p2_opt_row  = 0;
static bool           g_in_2p_match = false;

// Tab5 System Options (opened by pressing SELECT on Title Screen, persisted in NVS)
static bool           g_tab5_opt_open = false;
static Tab5OptionsView g_tab5_opt;

// Fast 320x240 native framebuffer in internal SRAM (150 KB) + dirty tracker
static uint16_t* g_native_fb = nullptr;
static uint16_t* g_prev_fb   = nullptr;
static uint16_t* g_dsi_fb    = nullptr; // Direct 720x1280 MIPI-DSI hardware framebuffer (0 LovyanGFX overhead!)
static bool      g_force_full_blit = true;

static void apply_tab5_settings() {
    M5.Display.setRotation(g_tab5_opt.rotate_180 ? 3 : 1);
    M5.Display.setBrightness((uint8_t)(g_tab5_opt.bright_pct * 255 / 100));
    g_audio.set_volume((uint8_t)(g_tab5_opt.volume_pct * 255 / 100));
    g_audio.set_audio_out_mode((AudioOutMode)g_tab5_opt.audio_out);
    tab5tris::setBatteryCharging(g_tab5_opt.charging);
    g_force_full_blit = true;
}

static void load_settings() {
    nvs_handle_t h;
    if (nvs_open("drmario", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "top_score", &g_saved_top_score);
        int32_t v = 70;
        if (nvs_get_i32(h, "vol", &v) == ESP_OK && v >= 0 && v <= 100) g_tab5_opt.volume_pct = (int)v;
        if (nvs_get_i32(h, "bri", &v) == ESP_OK && v >= 10 && v <= 100) g_tab5_opt.bright_pct = (int)v;
        uint8_t b = 1;
        if (nvs_get_u8(h, "rot180", &b) == ESP_OK) g_tab5_opt.rotate_180 = (b != 0);
        if (nvs_get_u8(h, "chg", &b) == ESP_OK)    g_tab5_opt.charging   = (b != 0);
        if (nvs_get_u8(h, "aout", &b) == ESP_OK && b <= 2) g_tab5_opt.audio_out = (int)b;
        if (nvs_get_u8(h, "snd_snes", &b) == ESP_OK) g_game.audio_style = (b != 0) ? STYLE_SNES : STYLE_NES;
        nvs_close(h);
    }
}

static void save_settings() {
    nvs_handle_t h;
    if (nvs_open("drmario", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, "vol", g_tab5_opt.volume_pct);
        nvs_set_i32(h, "bri", g_tab5_opt.bright_pct);
        nvs_set_u8(h, "rot180", g_tab5_opt.rotate_180 ? 1 : 0);
        nvs_set_u8(h, "chg", g_tab5_opt.charging ? 1 : 0);
        nvs_set_u8(h, "aout", (uint8_t)g_tab5_opt.audio_out);
        nvs_set_u8(h, "snd_snes", g_game.audio_style == STYLE_SNES ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_top_score(uint32_t val) {
    if (val <= g_saved_top_score) return;
    g_saved_top_score = val;
    nvs_handle_t h;
    if (nvs_open("drmario", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "top_score", val);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void on_game_sfx(SoundEvent ev, int combo) {
    if (g_game.demo_mode) return; // Mute gameplay SFX during Title Attract-Mode Demo
    g_audio.play_sfx(ev, combo);
}

static void sync_bgm() {
    g_audio.set_style(g_game.audio_style);
    if (g_in_2p_match) {
        if (g_2p.paused) { g_audio.set_muted(true); return; }
        g_audio.set_muted(false);
        if (g_2p.round_winner >= 0) {
            // Exact NES: round win = $06F5=11 (BGM_VS_WIN); 3-crown match win ($B2CF) = Stage Clear BGM
            g_audio.set_bgm(g_2p.match_over
                ? (g_game.music_track == MUSIC_CHILL ? BGM_CLEAR_CHILL : BGM_CLEAR_FEVER)
                : BGM_VS_WIN);
        } else if (g_game.music_track == MUSIC_FEVER) g_audio.set_bgm(BGM_FEVER);
        else if (g_game.music_track == MUSIC_CHILL)   g_audio.set_bgm(BGM_CHILL);
        else                                          g_audio.set_bgm(BGM_NONE);
        return;
    }
    if (g_game.demo_mode) {
        g_audio.set_muted(false);
        g_audio.set_bgm(BGM_TITLE); // Keep Title music playing seamlessly during Demo Mode
        return;
    }
    if (g_game.state == STATE_PAUSED) {
        g_audio.set_muted(true);
        return;
    }
    g_audio.set_muted(false);
    switch (g_game.state) {
        case STATE_TITLE:       g_audio.set_bgm(BGM_TITLE);  break;
        case STATE_OPTIONS:     g_audio.set_bgm(BGM_SELECT); break;
        case STATE_STAGE_CLEAR:  g_audio.set_bgm(g_game.music_track == MUSIC_CHILL ? BGM_CLEAR_CHILL : BGM_CLEAR_FEVER); break;
        case STATE_INTERMISSION: g_audio.set_bgm(g_game.intermission_stage >= 20 ? BGM_ENDING : BGM_INTERMISSION); break;
        case STATE_GAME_OVER:    g_audio.set_bgm(BGM_GAME_OVER); break;
        default:
            if (g_game.music_track == MUSIC_FEVER)      g_audio.set_bgm(BGM_FEVER);
            else if (g_game.music_track == MUSIC_CHILL) g_audio.set_bgm(BGM_CHILL);
            else                                        g_audio.set_bgm(BGM_NONE);
            break;
    }
}

// Ultra-fast direct MIPI-DSI 720x1280 sequential scanline blit (0 LovyanGFX rotation/byteswap overhead!)
// Writes contiguous 1440-byte cache-line bursts directly into the hardware DPI framebuffer with dirty-column skip.
static void present_4x3() {
    if (!g_dsi_fb) return;

    alignas(16) uint16_t row720[720];
    const bool rot180 = g_tab5_opt.rotate_180;
    const bool full   = g_force_full_blit || !g_prev_fb;
    int min_py = 1280, max_py = 0;

    for (int nx = 0; nx < NES_NATIVE_W; ++nx) {
        if (!full) {
            bool dirty = false;
            const uint16_t* cur = g_native_fb + nx;
            const uint16_t* prv = g_prev_fb   + nx;
            for (int ny = 0; ny < NES_NATIVE_H; ++ny) {
                if (cur[ny * NES_NATIVE_W] != prv[ny * NES_NATIVE_W]) { dirty = true; break; }
            }
            if (!dirty) continue;
        }

        // Expand 240 native pixels of column nx -> 720 contiguous portrait pixels in L1 cache
        const uint16_t* col = g_native_fb + nx;
        uint16_t* dst = row720;
        if (rot180) {
            // Rotation 3 (180 deg landscape): px = ny * 3, py = (319 - nx) * 4
            for (int ny = 0; ny < NES_NATIVE_H; ++ny) {
                uint16_t c = col[ny * NES_NATIVE_W];
                dst[0] = c; dst[1] = c; dst[2] = c;
                dst += 3;
            }
        } else {
            // Rotation 1 (0 deg landscape): px = (239 - ny) * 3, py = nx * 4
            for (int ny = NES_NATIVE_H - 1; ny >= 0; --ny) {
                uint16_t c = col[ny * NES_NATIVE_W];
                dst[0] = c; dst[1] = c; dst[2] = c;
                dst += 3;
            }
        }

        int py0 = rot180 ? ((NES_NATIVE_W - 1 - nx) * 4) : (nx * 4);
        uint16_t* p0 = g_dsi_fb + py0 * 720;
        memcpy(p0,            row720, 720 * sizeof(uint16_t));
        memcpy(p0 + 720,      row720, 720 * sizeof(uint16_t));
        memcpy(p0 + 720 * 2,  row720, 720 * sizeof(uint16_t));
        memcpy(p0 + 720 * 3,  row720, 720 * sizeof(uint16_t));

        if (py0 < min_py) min_py = py0;
        if (py0 + 4 > max_py) max_py = py0 + 4;
    }

    if (min_py < max_py) {
        size_t bytes = (size_t)(max_py - min_py) * 720 * sizeof(uint16_t);
        esp_cache_msync(g_dsi_fb + min_py * 720, bytes,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    if (g_prev_fb) {
        memcpy(g_prev_fb, g_native_fb, NES_NATIVE_W * NES_NATIVE_H * sizeof(uint16_t));
    }
    g_force_full_blit = false;
}

static void adjust_tab5_opt(int row, int dir) {
    if (row == 0) {
        g_tab5_opt.volume_pct += dir * 10;
        if (g_tab5_opt.volume_pct < 0) g_tab5_opt.volume_pct = 0;
        if (g_tab5_opt.volume_pct > 100) g_tab5_opt.volume_pct = 100;
    } else if (row == 1) {
        g_tab5_opt.bright_pct += dir * 10;
        if (g_tab5_opt.bright_pct < 10) g_tab5_opt.bright_pct = 10;
        if (g_tab5_opt.bright_pct > 100) g_tab5_opt.bright_pct = 100;
    } else if (row == 2) {
        g_tab5_opt.rotate_180 = !g_tab5_opt.rotate_180;
    } else if (row == 3) {
        g_tab5_opt.charging = !g_tab5_opt.charging;
    } else if (row == 4) {
        g_tab5_opt.audio_out = (g_tab5_opt.audio_out + (dir > 0 ? 1 : 2)) % 3;
    }
    apply_tab5_settings();
    save_settings();
    g_audio.play_sfx(SFX_MENU_TICK);
}

// Handle touch taps mapped to native 320x240 coordinates (nx = tx / 4, ny = ty / 3)
static void handle_tap(int tx, int ty) {
    int nx = tx / 4;
    int ny = ty / 3;
    const int ox = NES_STAGE_OX;

    if (g_tab5_opt_open) {
        // Inside Tab5 Options card (x=36..284, y=26..214)
        if (nx < 36 || nx > 284 || ny < 26 || ny > 214 || ny >= 190) {
            g_tab5_opt_open = false;
            g_audio.play_sfx(SFX_MENU_TICK);
            return;
        }
        int row = (ny - 58) / 22;
        if (row >= 0 && row < 5) {
            g_tab5_opt.selected_row = row;
            if (nx >= 176 && nx < 224) adjust_tab5_opt(row, -1);
            else if (nx >= 224)        adjust_tab5_opt(row, +1);
            else if (row >= 2)         adjust_tab5_opt(row, +1);
        }
        return;
    }

    if (g_in_2p_match) {
        if (g_2p.paused) {
            g_2p.paused = false;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (g_2p.round_winner >= 0) {
            g_audio.play_sfx(SFX_MENU_START);
            if (g_2p.match_over) {
                g_in_2p_match = false;
                g_game.state = STATE_OPTIONS;
            } else {
                g_2p.start_round();
            }
        } else if (tx >= 540 && tx <= 740 && ty < 130) {
            g_2p.paused = true;
            g_audio.play_sfx(SFX_MENU_TICK);
        }
        return;
    }

    if (g_game.demo_mode) {
        g_game.demo_mode = false;
        g_game.state = STATE_TITLE;
        g_title_idle_frames = 0;
        g_audio.play_sfx(SFX_MENU_TICK);
        return;
    }

    if (g_game.state == STATE_TITLE) {
        g_title_idle_frames = 0;
        // Top-right corner tap also opens Tab5 Options (alongside SELECT button!)
        if (nx > 256 && ny < 40) {
            g_tab5_opt_open = true;
            g_tab5_opt.selected_row = 0;
            g_audio.play_sfx(SFX_MENU_TICK);
            return;
        }
        if (ny >= 178 && ny <= 200) g_num_players = 2;
        else g_num_players = 1;
        g_audio.play_sfx(SFX_MENU_START);
        g_game.state = STATE_OPTIONS;
        g_opt_row = 0;
        g_p2_opt_row = 0;
        return;
    }

    if (g_game.state == STATE_OPTIONS) {
        if (g_opt_row >= 3) {
            // Options Page 2: blinking UP arrow returns to Page 1; NES/SNES toggles & saves to NVS!
            if (ny >= 48 && ny <= 78 && nx >= ox + 80 && nx <= ox + 176) {
                g_opt_row = 2;
                g_audio.play_sfx(SFX_MENU_TICK);
                return;
            }
            if (ny >= 112 && ny <= 160 && nx >= ox + 40 && nx <= ox + 216) {
                g_game.audio_style = (nx < ox + 128) ? STYLE_NES : STYLE_SNES;
                save_settings();
                g_audio.play_sfx(SFX_MENU_TICK);
                return;
            }
            if (ny < 46 || ny > 224 || nx < ox + 20 || nx > ox + 236) {
                g_audio.play_sfx(SFX_MENU_START);
                if (g_num_players == 2) {
                    g_in_2p_match = true;
                    g_2p.start_match(g_game.level, g_game.speed, g_p2_level, g_p2_speed,
                                     g_game.music_track, g_game.audio_style, on_game_sfx);
                } else {
                    g_game.start_new_game();
                }
            }
            return;
        }
        // Options Page 1:
        if (ny >= 70 && ny <= (g_num_players == 2 ? 95 : 108) && nx >= ox + 80 && nx <= ox + 176) {
            int lvl = (nx - (ox + 88) + 2) / 4;
            if (lvl < 0) lvl = 0;
            if (lvl > 20) lvl = 20;
            g_game.level = lvl;
            g_opt_row = 0;
            g_audio.play_sfx(SFX_MENU_TICK);
            return;
        }
        if (g_num_players == 2 && ny >= 96 && ny <= 116 && nx >= ox + 80 && nx <= ox + 176) {
            int lvl = (nx - (ox + 88) + 2) / 4;
            if (lvl < 0) lvl = 0;
            if (lvl > 20) lvl = 20;
            g_p2_level = lvl;
            g_p2_opt_row = 0;
            g_audio.play_sfx(SFX_MENU_TICK);
            return;
        }
        if (ny >= 126 && ny <= (g_num_players == 2 ? 148 : 162)) {
            g_opt_row = 1;
            if (nx < ox + 118)      g_game.speed = SPEED_LOW;
            else if (nx < ox + 158) g_game.speed = SPEED_MED;
            else                    g_game.speed = SPEED_HI;
            g_audio.play_sfx(SFX_MENU_TICK);
            return;
        }
        if (g_num_players == 2 && ny >= 149 && ny <= 168) {
            g_p2_opt_row = 1;
            if (nx < ox + 118)      g_p2_speed = SPEED_LOW;
            else if (nx < ox + 158) g_p2_speed = SPEED_MED;
            else                    g_p2_speed = SPEED_HI;
            g_audio.play_sfx(SFX_MENU_TICK);
            return;
        }
        if (ny >= 180 && ny <= 201) {
            g_opt_row = 2;
            if (nx < ox + 112)      g_game.music_track = MUSIC_FEVER;
            else if (nx < ox + 168) g_game.music_track = MUSIC_CHILL;
            else                    g_game.music_track = MUSIC_OFF;
            g_audio.play_sfx(SFX_MENU_TICK);
            return;
        }
        // Tap blinking DOWN arrow at bottom of expanded Options bottle -> flip to Page 2!
        if (ny >= 202 && ny <= 222 && nx >= ox + 80 && nx <= ox + 176) {
            g_opt_row = 3;
            g_audio.play_sfx(SFX_MENU_TICK);
            return;
        }
        if (ny < 52 || ny > 224 || nx < ox + 20 || nx > ox + 236) {
            g_audio.play_sfx(SFX_MENU_START);
            if (g_num_players == 2) {
                g_in_2p_match = true;
                g_2p.start_match(g_game.level, g_game.speed, g_p2_level, g_p2_speed,
                                 g_game.music_track, g_game.audio_style, on_game_sfx);
                g_2p.p[0].prev_pause = g_2p.p[1].prev_pause = true;
            } else {
                g_game.start_new_game();
            }
        }
        return;
    }

    if (g_game.state == STATE_PAUSED) {
        g_game.state = g_game.pre_pause_state;
        g_audio.play_sfx(SFX_MENU_START);
    } else if (g_game.state == STATE_STAGE_CLEAR && g_game.state_timer >= 20) {
        g_audio.play_sfx(SFX_MENU_START);
        if (g_game.should_trigger_intermission()) g_game.start_intermission();
        else g_game.start_level(g_game.level < 99 ? g_game.level + 1 : 99);
    } else if (g_game.state == STATE_INTERMISSION && g_game.state_timer >= 30) {
        g_audio.play_sfx(SFX_MENU_START);
        if (g_game.intermission_stage >= 20) g_game.state = STATE_OPTIONS;
        else g_game.start_level(g_game.level < 99 ? g_game.level + 1 : 99);
    } else if (g_game.state == STATE_GAME_OVER && g_game.state_timer >= 20) {
        g_audio.play_sfx(SFX_MENU_START);
        g_game.state = STATE_OPTIONS;
    }
}

static bool handle_usb_menu_keys(uint16_t pressed) {
    using namespace tab5tris;
    if (!pressed) return false;

    if (g_tab5_opt_open) {
        if (pressed & (Key::Select | Key::RotateAnticlockwise | Key::Pause | Key::Play)) {
            g_tab5_opt_open = false;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & Key::Up) {
            g_tab5_opt.selected_row = (g_tab5_opt.selected_row + 4) % 5;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & Key::Down) {
            g_tab5_opt.selected_row = (g_tab5_opt.selected_row + 1) % 5;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & Key::Left) {
            adjust_tab5_opt(g_tab5_opt.selected_row, -1);
        } else if (pressed & (Key::Right | Key::RotateClockwise)) {
            adjust_tab5_opt(g_tab5_opt.selected_row, +1);
        }
        return true;
    }

    if (g_in_2p_match) {
        if (pressed & (Key::Pause | Key::Play | Key::RotateClockwise)) {
            if (g_2p.round_winner >= 0) {
                g_audio.play_sfx(SFX_MENU_START);
                if (g_2p.match_over) { g_in_2p_match = false; g_game.state = STATE_OPTIONS; }
                else                 { g_2p.start_round(); g_2p.p[0].prev_pause = g_2p.p[1].prev_pause = true; }
                return true;
            }
        } else if (pressed & Key::Reset) {
            g_in_2p_match = false;
            g_game.state = STATE_OPTIONS;
            g_audio.play_sfx(SFX_MENU_TICK);
            return true;
        }
        return false;
    }

    if (g_game.demo_mode) {
        g_game.demo_mode = false;
        g_game.state = STATE_TITLE;
        g_title_idle_frames = 0;
        g_audio.play_sfx(SFX_MENU_TICK);
        return true;
    }

    if (g_game.state == STATE_TITLE) {
        g_title_idle_frames = 0;
        if (pressed & Key::Select) {
            g_tab5_opt_open = true;
            g_tab5_opt.selected_row = 0;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & (Key::Up | Key::Down)) {
            g_num_players = (g_num_players == 1) ? 2 : 1;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & (Key::Play | Key::Pause | Key::RotateClockwise | Key::Drop)) {
            g_audio.play_sfx(SFX_MENU_START);
            g_game.state = STATE_OPTIONS;
            g_opt_row = 0;
            g_p2_opt_row = 0;
        }
        return true;
    }

    if (g_game.state == STATE_OPTIONS) {
        if (pressed & (Key::RotateAnticlockwise | Key::Reset)) {
            g_game.state = STATE_TITLE;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & Key::Up) {
            g_opt_row = (g_opt_row + 3) % 4;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & Key::Down) {
            g_opt_row = (g_opt_row + 1) % 4;
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & Key::Left) {
            if (g_opt_row == 0 && g_game.level > 0) g_game.level--;
            else if (g_opt_row == 1) g_game.speed = (SpeedSetting)(((int)g_game.speed + 2) % 3);
            else if (g_opt_row == 2) g_game.music_track = (MusicTrack)(((int)g_game.music_track + 2) % 3);
            else if (g_opt_row == 3) { g_game.audio_style = (g_game.audio_style == STYLE_NES) ? STYLE_SNES : STYLE_NES; save_settings(); }
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & Key::Right) {
            if (g_opt_row == 0 && g_game.level < 20) g_game.level++;
            else if (g_opt_row == 1) g_game.speed = (SpeedSetting)(((int)g_game.speed + 1) % 3);
            else if (g_opt_row == 2) g_game.music_track = (MusicTrack)(((int)g_game.music_track + 1) % 3);
            else if (g_opt_row == 3) { g_game.audio_style = (g_game.audio_style == STYLE_NES) ? STYLE_SNES : STYLE_NES; save_settings(); }
            g_audio.play_sfx(SFX_MENU_TICK);
        } else if (pressed & (Key::Play | Key::Pause | Key::RotateClockwise)) {
            g_audio.play_sfx(SFX_MENU_START);
            if (g_num_players == 2) {
                g_in_2p_match = true;
                g_2p.start_match(g_game.level, g_game.speed, g_p2_level, g_p2_speed,
                                 g_game.music_track, g_game.audio_style, on_game_sfx);
                g_2p.p[0].prev_pause = g_2p.p[1].prev_pause = true;
            } else {
                g_game.start_new_game();
                g_game.prev_pause = true;
                g_game.prev_rot_cw = true;
            }
        }
        return true;
    }

    if (g_game.state == STATE_STAGE_CLEAR && g_game.state_timer >= 20 && (pressed & (Key::Play | Key::Pause | Key::RotateClockwise))) {
        g_audio.play_sfx(SFX_MENU_START);
        if (g_game.should_trigger_intermission()) {
            g_game.start_intermission();
        } else {
            g_game.start_level(g_game.level < 99 ? g_game.level + 1 : 99);
            g_game.prev_pause = true;
            g_game.prev_rot_cw = true;
        }
        return true;
    } else if (g_game.state == STATE_INTERMISSION && g_game.state_timer >= 30 && (pressed & (Key::Play | Key::Pause | Key::RotateClockwise))) {
        g_audio.play_sfx(SFX_MENU_START);
        if (g_game.intermission_stage >= 20) {
            g_game.state = STATE_OPTIONS;
        } else {
            g_game.start_level(g_game.level < 99 ? g_game.level + 1 : 99);
            g_game.prev_pause = true;
            g_game.prev_rot_cw = true;
        }
        return true;
    } else if (g_game.state == STATE_GAME_OVER && g_game.state_timer >= 20 && (pressed & (Key::Play | Key::Pause | Key::RotateClockwise))) {
        g_audio.play_sfx(SFX_MENU_START);
        g_game.state = STATE_OPTIONS;
        return true;
    } else if (g_game.state == STATE_PAUSED && (pressed & Key::Reset)) {
        g_game.state = STATE_OPTIONS;
        g_audio.play_sfx(SFX_MENU_TICK);
        return true;
    }
    return false;
}

static void merge_usb_keys(InputState& out, uint16_t held) {
    using namespace tab5tris;
    if (held & Key::Left)                out.left      = true;
    if (held & Key::Right)               out.right     = true;
    if (held & Key::Down)                out.down      = true;
    if (held & (Key::Drop | Key::Up))    out.hard_drop = true;
    if (held & Key::RotateClockwise)     out.rot_cw    = true;
    if (held & Key::RotateAnticlockwise) out.rot_ccw   = true;
    if (held & (Key::Pause | Key::Play)) out.pause     = true;
}

extern "C" void app_main(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    auto cfg = M5.config();
    cfg.internal_spk = true;
    cfg.internal_mic = false;
    M5.begin(cfg);

    // Default screen rotation = 180 deg (rotation 3), load persisted NVS settings
    g_tab5_opt.rotate_180 = true;
    load_settings();

    // Grab direct pointer to the 720x1280 MIPI-DSI hardware DPI framebuffer!
    if (auto* dsi = static_cast<lgfx::Panel_DSI*>(M5.Display.getPanel())) {
        g_dsi_fb = static_cast<uint16_t*>(dsi->config_detail().buffer);
        ESP_LOGI(TAG, "Direct MIPI-DSI framebuffer: %p (720x1280 RGB565)", g_dsi_fb);
    }

    // Allocate 320x240 native buffer in fast internal SRAM + previous frame for dirty-column skip
    g_native_fb = (uint16_t*)heap_caps_malloc(NES_NATIVE_W * NES_NATIVE_H * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!g_native_fb) g_native_fb = (uint16_t*)heap_caps_malloc(NES_NATIVE_W * NES_NATIVE_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    g_prev_fb = (uint16_t*)heap_caps_malloc(NES_NATIVE_W * NES_NATIVE_H * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!g_prev_fb) g_prev_fb = (uint16_t*)heap_caps_malloc(NES_NATIVE_W * NES_NATIVE_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    g_force_full_blit = true;

    StyleMode saved_audio = g_game.audio_style;
    g_game.init(g_saved_top_score);
    g_game.art_style = STYLE_NES;
    g_game.audio_style = saved_audio;
    g_game.on_sfx = on_game_sfx;

    g_audio.init();
    apply_tab5_settings();

    // Start Tab5 USB Host (Gamepad + Keyboard via rGnng/tab5tris HID stack)
    esp_err_t usb_err = tab5tris::startUsbInput(false);
    ESP_LOGI(TAG, "USB Host init: %s", esp_err_to_name(usb_err));

    static constexpr int64_t FRAME_US = 16667; // 60 FPS
    uint16_t prev_touch_mask = 0;

    while (true) {
        int64_t t0 = esp_timer_get_time();

        M5.update();
        g_audio.poll_headphone_jack();

        // Poll USB Gamepad & Keyboard
        const auto pad = tab5tris::readGamepad();
        const auto kb  = tab5tris::takeKeyboard();
        const auto pres = tab5tris::usbInputPresence();
        g_tab5_opt.usb_gamepad  = pres.gamepad;
        g_tab5_opt.usb_keyboard = pres.keyboard;
        g_tab5_opt.hp_plugged   = g_audio.is_headphone_connected();

        bool menu_consumed = handle_usb_menu_keys((uint16_t)(pad.keys.pressed | kb.keys.pressed));

        InputState in, in2;
        if (!g_tab5_opt_open && !menu_consumed) {
            if (g_in_2p_match) {
                // 2P: USB Gamepad controls P1; USB Keyboard controls P2 (touch also works on both halves!)
                merge_usb_keys(in,  pad.keys.held);
                merge_usb_keys(in2, kb.keys.held);
            } else {
                merge_usb_keys(in, (uint16_t)(pad.keys.held | kb.keys.held));
            }
        }

        lgfx::touch_point_t tp[5];
        int touch_count = M5.Display.getTouch(tp, 5);
        uint16_t curr_touch_mask = 0;

        for (int i = 0; i < touch_count; ++i) {
            int tx = tp[i].x;
            int ty = tp[i].y;
            uint16_t bit = (uint16_t)(1u << (tp[i].id & 15));
            curr_touch_mask |= bit;

            if ((prev_touch_mask & bit) == 0) {
                handle_tap(tx, ty);
            }

            if (!g_tab5_opt_open && g_in_2p_match && !g_2p.paused && g_2p.round_winner < 0) {
                InputState& target = (tx < 640) ? in : in2;
                int lx = (tx < 640) ? tx : (tx - 640);
                if (ty < 220)      target.hard_drop = true;
                else if (ty > 580) target.down      = true;
                else if (lx < 190) target.left      = true;
                else if (lx < 380) target.right     = true;
                else if (lx < 510) target.rot_ccw   = true;
                else               target.rot_cw    = true;
            } else if (!g_tab5_opt_open && !g_in_2p_match && g_game.state == STATE_PLAYING) {
                if (tx < 420) {
                    if (ty < 360)      in.hard_drop = true;
                    else if (ty > 560) in.down      = true;
                    else if (tx < 210) in.left      = true;
                    else               in.right     = true;
                } else if (tx > 860) {
                    if (ty < 220)       in.pause   = true;
                    else if (tx < 1070) in.rot_ccw = true;
                    else                in.rot_cw  = true;
                }
            }
        }
        prev_touch_mask = curr_touch_mask;

        // Authentic NES PPU screen-blanking blackout (~14 frames / 230ms) on major scene transitions
        int scene_key = g_in_2p_match ? 400
                      : (g_game.state == STATE_TITLE        ? 0
                      : (g_game.state == STATE_OPTIONS      ? 1
                      : (g_game.state == STATE_INTERMISSION ? (300 + g_game.intermission_stage)
                      : (200 + g_game.level + (g_game.demo_mode ? 500 : 0)))));
        if (g_last_scene_key >= 0 && scene_key != g_last_scene_key) {
            g_blackout_frames = 14;
        }
        g_last_scene_key = scene_key;

        if (g_blackout_frames > 0) {
            g_blackout_frames--;
            sync_bgm();
            memset(g_native_fb, 0, NES_NATIVE_W * NES_NATIVE_H * sizeof(uint16_t));
        } else if (g_in_2p_match) {
            g_2p.update(in, in2);
            sync_bgm();
            g_ppu.render_2p(g_native_fb, g_2p);
        } else {
            if (!g_tab5_opt_open) {
                if (g_game.state == STATE_TITLE) {
                    g_title_idle_frames++;
                    if (g_title_idle_frames >= 720) { // ~12s idle -> Attract-Mode Demo!
                        g_title_idle_frames = 0;
                        g_game.start_demo();
                    }
                }
                if (g_game.demo_mode) {
                    in = g_game.compute_demo_input();
                }
                g_game.update(in);
            }
            if (!g_game.demo_mode && g_game.top_score > g_saved_top_score) {
                save_top_score(g_game.top_score);
            }
            sync_bgm();
            g_ppu.render(g_native_fb, g_game, g_opt_row, g_num_players, g_p2_level, g_p2_speed, g_p2_opt_row);
            if (g_tab5_opt_open) {
                g_ppu.render_tab5_options(g_native_fb, g_tab5_opt);
            }
        }
        present_4x3();

        int64_t elapsed = esp_timer_get_time() - t0;
        if (elapsed < FRAME_US) {
            int delay_ms = (int)((FRAME_US - elapsed) / 1000);
            if (delay_ms > 0) vTaskDelay(pdMS_TO_TICKS(delay_ms));
        } else {
            vTaskDelay(1);
        }
    }
}
