#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <mutex>

#include "../tab5/main/drmario_game.h"
#include "../tab5/main/nes_ppu_render.h"
#include "../tab5/main/nes_music_adpcm.h"
#include "../tab5/main/nes_sfx_pcm.h"

static constexpr int SCREEN_W = 1280;
static constexpr int SCREEN_H = 720;

static uint16_t g_native_fb[NES_NATIVE_W * NES_NATIVE_H];
static uint16_t g_screen_fb[SCREEN_W * SCREEN_H];

// Seamless-loop IMA-ADPCM BGM (NES + SNES) + Real NES 2A03 PCM SFX
static const int IMA_IDX[16] = { -1,-1,-1,-1,2,4,6,8, -1,-1,-1,-1,2,4,6,8 };
static const int IMA_STEP[89] = {
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
    157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,
    1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,
    10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767
};

enum BgmId : uint8_t { BGM_NONE = 0, BGM_TITLE, BGM_SELECT, BGM_FEVER, BGM_CHILL, BGM_CLEAR_FEVER, BGM_CLEAR_CHILL, BGM_GAME_OVER };
static std::atomic<int>  g_bgm{ BGM_NONE };
static std::atomic<int>  g_style{ STYLE_NES };
static std::atomic<bool> g_bgm_changed{ false };
static std::atomic<bool> g_muted{ false };

static const AdpcmTrackInfo* g_track = nullptr;
static uint32_t g_adpcm_pos = 0;
static int g_adpcm_pred = 0, g_adpcm_step = 0;

struct PcmVoice { const int16_t* data = nullptr; int len = 0; int pos = 0; };
static std::mutex g_sfx_mtx;
static PcmVoice g_sfx[3];

static void play_sfx(SoundEvent ev, int /*combo*/ = 0) {
    if (g_muted.load() || ev == SFX_NONE) return;
    PcmVoice v;
    switch (ev) {
        case SFX_MOVE:        v = { NES_SFX_MOVE,        NES_SFX_MOVE_LEN,        0 }; break;
        case SFX_ROTATE:      v = { NES_SFX_ROTATE,      NES_SFX_ROTATE_LEN,      0 }; break;
        case SFX_LAND:        v = { NES_SFX_LAND,        NES_SFX_LAND_LEN,        0 }; break;
        case SFX_CLEAR:       v = { NES_SFX_CLEAR,       NES_SFX_CLEAR_LEN,       0 }; break;
        case SFX_VIRUS_CLEAR: v = { NES_SFX_VIRUS_CLEAR, NES_SFX_VIRUS_CLEAR_LEN, 0 }; break;
        case SFX_FALL:        v = { NES_SFX_FALL,        NES_SFX_FALL_LEN,        0 }; break;
        case SFX_MENU_TICK:   v = { NES_SFX_MENU_TICK,   NES_SFX_MENU_TICK_LEN,   0 }; break;
        case SFX_MENU_START:  v = { NES_SFX_MENU_START,  NES_SFX_MENU_START_LEN,  0 }; break;
        default: return;
    }
    std::lock_guard<std::mutex> lk(g_sfx_mtx);
    int slot = 0;
    for (int i = 0; i < 3; ++i) if (!g_sfx[i].data || g_sfx[i].pos >= g_sfx[i].len) { slot = i; break; }
    g_sfx[slot] = v;
}

static void sdl_audio_cb(void*, Uint8* stream, int len) {
    int16_t* out = (int16_t*)stream;
    int count = len / 2;
    if (g_muted.load()) { memset(out, 0, len); return; }

    if (g_bgm_changed.exchange(false)) {
        BgmId id = (BgmId)g_bgm.load();
        bool snes = (g_style.load() == STYLE_SNES);
        g_adpcm_pos = 0; g_adpcm_pred = 0; g_adpcm_step = 0;
        switch (id) {
            case BGM_TITLE:       g_track = snes ? &SNES_BGM_TITLE       : &NES_BGM_TITLE;       break;
            case BGM_SELECT:      g_track = snes ? &SNES_BGM_TITLE       : &NES_BGM_SELECT;      break;
            case BGM_FEVER:       g_track = snes ? &SNES_BGM_FEVER       : &NES_BGM_FEVER;       break;
            case BGM_CHILL:       g_track = snes ? &SNES_BGM_CHILL       : &NES_BGM_CHILL;       break;
            case BGM_CLEAR_FEVER: g_track = snes ? &SNES_BGM_STAGE_CLEAR : &NES_BGM_CLEAR_FEVER; break;
            case BGM_CLEAR_CHILL: g_track = snes ? &SNES_BGM_STAGE_CLEAR : &NES_BGM_CLEAR_CHILL; break;
            case BGM_GAME_OVER:   g_track = snes ? &SNES_BGM_GAME_OVER   : &NES_BGM_GAME_OVER;   break;
            default:              g_track = nullptr;                                             break;
        }
    }

    PcmVoice sfx[3];
    { std::lock_guard<std::mutex> lk(g_sfx_mtx); memcpy(sfx, g_sfx, sizeof(sfx)); }

    for (int i = 0; i < count; ++i) {
        int32_t sample = 0;
        if (g_track && g_adpcm_pos < g_track->total_samples) {
            uint8_t byte = g_track->data[g_adpcm_pos >> 1];
            int nibble = (g_adpcm_pos & 1) ? (byte >> 4) : (byte & 0x0F);
            int step = IMA_STEP[g_adpcm_step];
            int vpdiff = step >> 3;
            if (nibble & 4) vpdiff += step;
            if (nibble & 2) vpdiff += step >> 1;
            if (nibble & 1) vpdiff += step >> 2;
            if (nibble & 8) g_adpcm_pred -= vpdiff; else g_adpcm_pred += vpdiff;
            if (g_adpcm_pred > 32767) g_adpcm_pred = 32767;
            if (g_adpcm_pred < -32768) g_adpcm_pred = -32768;
            g_adpcm_step += IMA_IDX[nibble];
            if (g_adpcm_step < 0) g_adpcm_step = 0;
            if (g_adpcm_step > 88) g_adpcm_step = 88;
            sample = (g_adpcm_pred * 3) >> 2;
            g_adpcm_pos++;
            if (g_adpcm_pos >= g_track->total_samples && g_track->loops) {
                g_adpcm_pos  = g_track->loop_start;
                g_adpcm_pred = g_track->loop_pred;
                g_adpcm_step = g_track->loop_step;
            }
        }
        for (int s = 0; s < 3; ++s) {
            if (sfx[s].data && sfx[s].pos < sfx[s].len) sample += sfx[s].data[sfx[s].pos++];
        }
        if (sample > 32767) sample = 32767;
        if (sample < -32768) sample = -32768;
        out[i] = (int16_t)sample;
    }

    std::lock_guard<std::mutex> lk(g_sfx_mtx);
    for (int s = 0; s < 3; ++s) {
        if (g_sfx[s].data == sfx[s].data && g_sfx[s].pos <= sfx[s].pos) {
            g_sfx[s].pos = sfx[s].pos;
            if (g_sfx[s].pos >= g_sfx[s].len) g_sfx[s].data = nullptr;
        }
    }
}

static void blit_4x3_to_screen() {
    for (int y = 0; y < NES_NATIVE_H; ++y) {
        const uint16_t* src = &g_native_fb[y * NES_NATIVE_W];
        uint16_t* dst0 = &g_screen_fb[(y * 3 + 0) * SCREEN_W];
        uint16_t* dst1 = &g_screen_fb[(y * 3 + 1) * SCREEN_W];
        uint16_t* dst2 = &g_screen_fb[(y * 3 + 2) * SCREEN_W];
        for (int x = 0; x < NES_NATIVE_W; ++x) {
            uint16_t c = src[x];
            dst0[0] = dst0[1] = dst0[2] = dst0[3] = c; dst0 += 4;
            dst1[0] = dst1[1] = dst1[2] = dst1[3] = c; dst1 += 4;
            dst2[0] = dst2[1] = dst2[2] = dst2[3] = c; dst2 += 4;
        }
    }
}

static DrMarioGame    g_game;
static DrMario2P      g_2p;
static NesPpuRenderer g_ppu;
static int            g_opt_row     = 0;
static int            g_num_players = 1;
static int            g_p2_level    = 0;
static SpeedSetting   g_p2_speed    = SPEED_MED;
static int            g_p2_opt_row  = 0;
static bool           g_in_2p_match = false;

static void sync_bgm() {
    if (g_style.load() != (int)g_game.audio_style) {
        g_style.store((int)g_game.audio_style);
        g_bgm_changed.store(true);
    }
    if (g_in_2p_match) {
        if (g_2p.paused) { g_muted.store(true); return; }
        g_muted.store(false);
        BgmId want = BGM_NONE;
        if (g_2p.round_winner >= 0) {
            want = g_2p.match_over ? BGM_GAME_OVER : (g_game.music_track == MUSIC_CHILL ? BGM_CLEAR_CHILL : BGM_CLEAR_FEVER);
        } else if (g_game.music_track == MUSIC_FEVER) want = BGM_FEVER;
        else if (g_game.music_track == MUSIC_CHILL)   want = BGM_CHILL;
        if (g_bgm.load() != (int)want) { g_bgm.store((int)want); g_bgm_changed.store(true); }
        return;
    }
    if (g_game.state == STATE_PAUSED) { g_muted.store(true); return; }
    g_muted.store(false);
    BgmId want = BGM_NONE;
    if (g_game.state == STATE_TITLE)             want = BGM_TITLE;
    else if (g_game.state == STATE_OPTIONS)      want = BGM_SELECT;
    else if (g_game.state == STATE_STAGE_CLEAR)  want = (g_game.music_track == MUSIC_CHILL ? BGM_CLEAR_CHILL : BGM_CLEAR_FEVER);
    else if (g_game.state == STATE_GAME_OVER)    want = BGM_GAME_OVER;
    else if (g_game.music_track == MUSIC_FEVER)  want = BGM_FEVER;
    else if (g_game.music_track == MUSIC_CHILL)  want = BGM_CHILL;
    if (g_bgm.load() != (int)want) { g_bgm.store((int)want); g_bgm_changed.store(true); }
}

int main(int, char**) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) return 1;
    SDL_Window* win = SDL_CreateWindow(
        "Dr. Mario NES — Exact ROM 1P & 2P VS + Seamless NES/SNES Music (320x240 4x3 = 1280x720)",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, 1280, 720);
    SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, 1280, 720);

    SDL_AudioSpec want = {}, have = {};
    want.freq = NES_ADPCM_RATE; want.format = AUDIO_S16LSB; want.channels = 1;
    want.samples = 512; want.callback = sdl_audio_cb;
    SDL_AudioDeviceID adev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (adev) SDL_PauseAudioDevice(adev, 0);

    g_game.init(10000);
    g_game.on_sfx = play_sfx;

    bool running = true;
    while (running) {
        uint32_t t0 = SDL_GetTicks();
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;
            else if (e.type == SDL_KEYDOWN && !e.key.repeat) {
                SDL_Keycode k = e.key.keysym.sym;
                if (g_in_2p_match) {
                    if (k == SDLK_ESCAPE) {
                        play_sfx(SFX_MENU_TICK);
                        g_in_2p_match = false;
                        g_game.state = STATE_OPTIONS;
                    } else if (k == SDLK_RETURN) {
                        if (g_2p.paused) g_2p.paused = false;
                        else if (g_2p.round_winner >= 0) {
                            play_sfx(SFX_MENU_START);
                            if (g_2p.match_over) {
                                g_in_2p_match = false;
                                g_game.state = STATE_OPTIONS;
                            } else {
                                g_2p.start_round();
                            }
                        }
                    }
                } else if (g_game.state == STATE_TITLE) {
                    if (k == SDLK_ESCAPE) running = false;
                    else if (k == SDLK_UP || k == SDLK_DOWN || k == SDLK_w || k == SDLK_s) {
                        g_num_players = (g_num_players == 1) ? 2 : 1;
                        play_sfx(SFX_MENU_TICK);
                    } else if (k == SDLK_RETURN || k == SDLK_SPACE || k == SDLK_x || k == SDLK_z) {
                        play_sfx(SFX_MENU_START);
                        g_game.state = STATE_OPTIONS;
                        g_opt_row = 0;
                        g_p2_opt_row = 0;
                    }
                } else if (g_game.state == STATE_OPTIONS) {
                    if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE) {
                        play_sfx(SFX_MENU_TICK);
                        g_game.state = STATE_TITLE;
                    } else if (g_num_players == 2 && (k == SDLK_w || k == SDLK_s)) {
                        g_p2_opt_row = (g_p2_opt_row == 0) ? 1 : 0;
                        play_sfx(SFX_MENU_TICK);
                    } else if (g_num_players == 2 && k == SDLK_a) {
                        if (g_p2_opt_row == 0 && g_p2_level > 0) g_p2_level--;
                        else if (g_p2_opt_row == 1) g_p2_speed = (SpeedSetting)(((int)g_p2_speed + 2) % 3);
                        play_sfx(SFX_MENU_TICK);
                    } else if (g_num_players == 2 && k == SDLK_d) {
                        if (g_p2_opt_row == 0 && g_p2_level < 20) g_p2_level++;
                        else if (g_p2_opt_row == 1) g_p2_speed = (SpeedSetting)(((int)g_p2_speed + 1) % 3);
                        play_sfx(SFX_MENU_TICK);
                    } else if (k == SDLK_UP || (g_num_players == 1 && k == SDLK_w)) {
                        g_opt_row = (g_opt_row + 3) % 4;
                        play_sfx(SFX_MENU_TICK);
                    } else if (k == SDLK_DOWN || (g_num_players == 1 && k == SDLK_s)) {
                        g_opt_row = (g_opt_row + 1) % 4;
                        play_sfx(SFX_MENU_TICK);
                    } else if (k == SDLK_LEFT || (g_num_players == 1 && k == SDLK_a)) {
                        if (g_opt_row == 0 && g_game.level > 0) g_game.level--;
                        else if (g_opt_row == 1) g_game.speed = (SpeedSetting)(((int)g_game.speed + 2) % 3);
                        else if (g_opt_row == 2) g_game.music_track = (MusicTrack)(((int)g_game.music_track + 2) % 3);
                        else if (g_opt_row == 3) g_game.audio_style = (g_game.audio_style == STYLE_NES) ? STYLE_SNES : STYLE_NES;
                        play_sfx(SFX_MENU_TICK);
                    } else if (k == SDLK_RIGHT || (g_num_players == 1 && k == SDLK_d)) {
                        if (g_opt_row == 0 && g_game.level < 20) g_game.level++;
                        else if (g_opt_row == 1) g_game.speed = (SpeedSetting)(((int)g_game.speed + 1) % 3);
                        else if (g_opt_row == 2) g_game.music_track = (MusicTrack)(((int)g_game.music_track + 1) % 3);
                        else if (g_opt_row == 3) g_game.audio_style = (g_game.audio_style == STYLE_NES) ? STYLE_SNES : STYLE_NES;
                        play_sfx(SFX_MENU_TICK);
                    } else if (k == SDLK_RETURN || k == SDLK_SPACE) {
                        play_sfx(SFX_MENU_START);
                        if (g_num_players == 2) {
                            g_in_2p_match = true;
                            g_2p.start_match(g_game.level, g_game.speed, g_p2_level, g_p2_speed,
                                             g_game.music_track, g_game.audio_style, play_sfx);
                        } else {
                            g_game.start_new_game();
                        }
                    }
                } else {
                    if (k == SDLK_ESCAPE) {
                        play_sfx(SFX_MENU_TICK);
                        g_game.state = STATE_OPTIONS;
                    } else if (k == SDLK_RETURN) {
                        if (g_game.state == STATE_PAUSED) g_game.state = STATE_PLAYING;
                        else if (g_game.state == STATE_STAGE_CLEAR) { play_sfx(SFX_MENU_START); g_game.start_level(g_game.level < 99 ? g_game.level + 1 : 99); }
                        else if (g_game.state == STATE_GAME_OVER) { play_sfx(SFX_MENU_START); g_game.state = STATE_OPTIONS; }
                    }
                }
            }
        }

        const Uint8* ks = SDL_GetKeyboardState(nullptr);
        if (g_in_2p_match) {
            // P1 (Left bottle): A/D move, S soft drop, Q/E rotate, W/LShift/F hard drop
            InputState in1, in2;
            in1.left      = ks[SDL_SCANCODE_A];
            in1.right     = ks[SDL_SCANCODE_D];
            in1.down      = ks[SDL_SCANCODE_S];
            in1.rot_ccw   = ks[SDL_SCANCODE_Q];
            in1.rot_cw    = ks[SDL_SCANCODE_E];
            in1.hard_drop = ks[SDL_SCANCODE_W] || ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_F];
            in1.pause     = ks[SDL_SCANCODE_P];

            // P2 (Right bottle): Arrows move/down, Z/X or ,/. rotate, Up/Space/RShift hard drop
            in2.left      = ks[SDL_SCANCODE_LEFT];
            in2.right     = ks[SDL_SCANCODE_RIGHT];
            in2.down      = ks[SDL_SCANCODE_DOWN];
            in2.rot_ccw   = ks[SDL_SCANCODE_Z] || ks[SDL_SCANCODE_COMMA];
            in2.rot_cw    = ks[SDL_SCANCODE_X] || ks[SDL_SCANCODE_PERIOD];
            in2.hard_drop = ks[SDL_SCANCODE_UP] || ks[SDL_SCANCODE_SPACE] || ks[SDL_SCANCODE_RSHIFT];
            in2.pause     = false;

            g_2p.update(in1, in2);
            sync_bgm();
            g_ppu.render_2p(g_native_fb, g_2p);
        } else {
            InputState in;
            if (g_game.state == STATE_PLAYING || g_game.state == STATE_PAUSED) {
                in.left      = ks[SDL_SCANCODE_LEFT]  || ks[SDL_SCANCODE_A];
                in.right     = ks[SDL_SCANCODE_RIGHT] || ks[SDL_SCANCODE_D];
                in.down      = ks[SDL_SCANCODE_DOWN]  || ks[SDL_SCANCODE_S];
                in.hard_drop = ks[SDL_SCANCODE_SPACE] || ks[SDL_SCANCODE_UP] || ks[SDL_SCANCODE_W];
                in.rot_ccw   = ks[SDL_SCANCODE_Z];
                in.rot_cw    = ks[SDL_SCANCODE_X];
                in.pause     = ks[SDL_SCANCODE_P];
            }
            g_game.update(in);
            sync_bgm();
            g_ppu.render(g_native_fb, g_game, g_opt_row, g_num_players, g_p2_level, g_p2_speed, g_p2_opt_row);
        }
        blit_4x3_to_screen();

        SDL_UpdateTexture(tex, nullptr, g_screen_fb, SCREEN_W * sizeof(uint16_t));
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, nullptr, nullptr);
        SDL_RenderPresent(ren);

        uint32_t dt = SDL_GetTicks() - t0;
        if (dt < 16) SDL_Delay(16 - dt);
    }

    if (adev) SDL_CloseAudioDevice(adev);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
