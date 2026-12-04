#include "drmario_audio.h"
#include "nes_music_adpcm.h"
#include "nes_sfx_pcm.h"
#include <M5Unified.h>
#include <esp_timer.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include <atomic>

static const char* TAG = "drmario_audio";
static constexpr int CHUNK_SAMPLES = 256; // 11.6 ms @ 22050 Hz -> crisp low-latency SFX!
static constexpr int RING_BUFFERS  = 4;

static const int IMA_IDX[16] = { -1,-1,-1,-1,2,4,6,8, -1,-1,-1,-1,2,4,6,8 };
static const int IMA_STEP[89] = {
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
    157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,
    1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,
    10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767
};

static std::atomic<int>  g_bgm{ BGM_NONE };
static std::atomic<int>  g_style{ STYLE_NES };
static std::atomic<bool> g_bgm_changed{ false };
static std::atomic<bool> g_muted{ false };

static const AdpcmTrackInfo* g_track = nullptr;
static uint32_t              g_adpcm_pos  = 0;
static int                   g_adpcm_pred = 0;
static int                   g_adpcm_step = 0;

struct PcmVoice {
    const int16_t* data = nullptr;
    int len = 0;
    int pos = 0;
};

static portMUX_TYPE g_sfx_mux = portMUX_INITIALIZER_UNLOCKED;
static PcmVoice     g_sfx[4];
static int16_t      g_pcm_buf[RING_BUFFERS][CHUNK_SAMPLES];
static int32_t      g_mute_env = 256; // 0..256 smooth anti-pop ramp on pause/unpause
static int32_t      g_last_out = 0;

// Tab5 PI4IOE5V6408 IO Expander 0 (0x43) headphone jack sensing
static constexpr uint8_t PI4IO_IO0_ADDR = 0x43;
static constexpr uint8_t PI4IO_REG_IN   = 0x0F;
static constexpr uint8_t PI4IO_REG_OUT  = 0x05;
static constexpr uint8_t BIT_HP_DET     = (1u << 7); // 1 = headphone plugged in
static constexpr uint8_t BIT_SPK_EN     = (1u << 1); // 1 = internal speaker amp enabled
static int          g_last_hp_state  = -1;
static int          g_last_spk_on    = -1;
static AudioOutMode g_audio_out_mode = AUDIO_AUTO;
static int64_t      g_next_hp_poll   = 0;

void DrMarioAudio::init() {
    // Use M5.begin()'s native ES8388 + I2S hardware config (proven crisp on speaker & 3.5mm jack!)
    // 1. Disable ES8388 DACSoftRamp (reg 25) & ClickFree zero-data auto-mute (reg 28) -> 0 pop, 0 cutoff!
    // 2. Lower 3.5mm headphone analog output gain LOUT2/ROUT2 (reg 48/49) from 0x21 (+3dB) to 0x1A (-7.5dB)
    //    to slash headphone analog noise floor by >10 dB!
    M5.In_I2C.writeRegister8(0x10, 25, 0x00, 100000);
    M5.In_I2C.writeRegister8(0x10, 28, 0x00, 100000);
    M5.In_I2C.writeRegister8(0x10, 48, 0x1A, 100000);
    M5.In_I2C.writeRegister8(0x10, 49, 0x1A, 100000);

    M5.Speaker.setVolume(180);
    memset(g_pcm_buf, 0, sizeof(g_pcm_buf));
    M5.Speaker.playRaw(g_pcm_buf[0], CHUNK_SAMPLES, NES_ADPCM_RATE, false, 1, 0, false);
    M5.Speaker.playRaw(g_pcm_buf[1], CHUNK_SAMPLES, NES_ADPCM_RATE, false, 1, 0, false);
    poll_headphone_jack();
    xTaskCreatePinnedToCore(audio_task_fn, "drmario_audio", 4096, this, 6, nullptr, 1);
}

void DrMarioAudio::set_volume(uint8_t vol) {
    M5.Speaker.setVolume(vol == 0 ? 1 : vol);
}

void DrMarioAudio::set_audio_out_mode(AudioOutMode mode) {
    if (mode == g_audio_out_mode) return;
    g_audio_out_mode = mode;
    g_last_spk_on = -1;
    g_next_hp_poll = 0;
    poll_headphone_jack();
}

bool DrMarioAudio::is_headphone_connected() const {
    return g_last_hp_state == 1;
}

void DrMarioAudio::set_bgm(BgmId bgm) {
    if (g_bgm.load() != (int)bgm) {
        g_bgm.store((int)bgm);
        g_bgm_changed.store(true);
    }
}

void DrMarioAudio::set_style(StyleMode style) {
    if (g_style.load() != (int)style) {
        g_style.store((int)style);
        g_bgm_changed.store(true);
    }
}

void DrMarioAudio::set_muted(bool muted) {
    g_muted.store(muted);
}

void DrMarioAudio::poll_headphone_jack() {
    int64_t now = esp_timer_get_time();
    if (now < g_next_hp_poll) return;
    g_next_hp_poll = now + 100000;

    uint8_t in_val = M5.In_I2C.readRegister8(PI4IO_IO0_ADDR, PI4IO_REG_IN, 400000);
    int plugged = (in_val & BIT_HP_DET) ? 1 : 0;
    g_last_hp_state = plugged;

    int want_spk = 1;
    if (g_audio_out_mode == AUDIO_AUTO)         want_spk = plugged ? 0 : 1;
    else if (g_audio_out_mode == AUDIO_SPEAKER) want_spk = 1;
    else                                        want_spk = 0;

    if (want_spk != g_last_spk_on) {
        g_last_spk_on = want_spk;
        uint8_t out_val = M5.In_I2C.readRegister8(PI4IO_IO0_ADDR, PI4IO_REG_OUT, 400000);
        if (want_spk) out_val |= BIT_SPK_EN;
        else          out_val &= ~BIT_SPK_EN;
        M5.In_I2C.writeRegister8(PI4IO_IO0_ADDR, PI4IO_REG_OUT, out_val, 400000);
        ESP_LOGI(TAG, "Audio out: hp=%d mode=%d -> speaker=%s",
                 plugged, (int)g_audio_out_mode, want_spk ? "ON" : "OFF");
    }
}

void DrMarioAudio::play_sfx(SoundEvent ev, int /*combo_level*/) {
    if (ev == SFX_NONE) return;
    PcmVoice v;
    switch (ev) {
        case SFX_MOVE:        v = { NES_SFX_MOVE,        (int)(sizeof(NES_SFX_MOVE)/2),        0 }; break;
        case SFX_ROTATE:      v = { NES_SFX_ROTATE,      (int)(sizeof(NES_SFX_ROTATE)/2),      0 }; break;
        case SFX_LAND:        v = { NES_SFX_LAND,        (int)(sizeof(NES_SFX_LAND)/2),        0 }; break;
        case SFX_CLEAR:         v = { NES_SFX_CLEAR,         (int)(sizeof(NES_SFX_CLEAR)/2),         0 }; break;
        case SFX_VIRUS_CLEAR:   v = { NES_SFX_VIRUS_CLEAR,   (int)(sizeof(NES_SFX_VIRUS_CLEAR)/2),   0 }; break;
        case SFX_VIRUS_EXTINCT: v = { NES_SFX_VIRUS_EXTINCT, (int)(sizeof(NES_SFX_VIRUS_EXTINCT)/2), 0 }; break;
        case SFX_SPEED_UP:      v = { NES_SFX_SPEED_UP,      (int)(sizeof(NES_SFX_SPEED_UP)/2),      0 }; break;
        case SFX_GARBAGE:       v = { NES_SFX_GARBAGE,       (int)(sizeof(NES_SFX_GARBAGE)/2),       0 }; break;
        case SFX_FALL:          v = { NES_SFX_FALL,          (int)(sizeof(NES_SFX_FALL)/2),          0 }; break;
        case SFX_MENU_TICK:   v = { NES_SFX_MENU_TICK,   (int)(sizeof(NES_SFX_MENU_TICK)/2),   0 }; break;
        case SFX_MENU_START:  v = { NES_SFX_MENU_START,  (int)(sizeof(NES_SFX_MENU_START)/2),  0 }; break;
        default: return;
    }
    portENTER_CRITICAL(&g_sfx_mux);
    int slot = 0;
    for (int i = 0; i < 4; ++i) {
        if (!g_sfx[i].data || g_sfx[i].pos >= g_sfx[i].len) { slot = i; break; }
    }
    g_sfx[slot] = v;
    portEXIT_CRITICAL(&g_sfx_mux);
}

static const AdpcmTrackInfo* lookup_track(BgmId id, bool snes) {
    switch (id) {
        case BGM_TITLE:       return snes ? &SNES_BGM_TITLE       : &NES_BGM_TITLE;
        case BGM_SELECT:      return snes ? &SNES_BGM_TITLE       : &NES_BGM_SELECT;
        case BGM_FEVER:       return snes ? &SNES_BGM_FEVER       : &NES_BGM_FEVER;
        case BGM_CHILL:       return snes ? &SNES_BGM_CHILL       : &NES_BGM_CHILL;
        case BGM_CLEAR_FEVER: return snes ? &SNES_BGM_STAGE_CLEAR : &NES_BGM_CLEAR_FEVER;
        case BGM_CLEAR_CHILL: return snes ? &SNES_BGM_STAGE_CLEAR : &NES_BGM_CLEAR_CHILL;
        case BGM_GAME_OVER:   return snes ? &SNES_BGM_GAME_OVER   : &NES_BGM_GAME_OVER;
        case BGM_VS_WIN:       return snes ? &SNES_BGM_STAGE_CLEAR : &NES_BGM_VS_WIN;
        case BGM_INTERMISSION: return &NES_BGM_INTERMISSION;
        case BGM_ENDING:       return &NES_BGM_ENDING;
        default:               return nullptr;
    }
}

void DrMarioAudio::render_chunk(int16_t* out, int count) {
    bool muted = g_muted.load();
    bool switched = false;

    // Race-free track selection: compare desired track pointer directly on every chunk!
    const AdpcmTrackInfo* want = lookup_track((BgmId)g_bgm.load(), g_style.load() == STYLE_SNES);
    if (want != g_track || g_bgm_changed.exchange(false)) {
        if (want != g_track) {
            g_track = want;
            g_adpcm_pos = 0; g_adpcm_pred = 0; g_adpcm_step = 0;
            switched = true;
        }
    }

    PcmVoice sfx[4];
    portENTER_CRITICAL(&g_sfx_mux);
    memcpy(sfx, g_sfx, sizeof(sfx));
    portEXIT_CRITICAL(&g_sfx_mux);

    const int32_t target_env = muted ? 0 : 256;
    int32_t prev_step = switched ? g_last_out : 0;

    for (int i = 0; i < count; ++i) {
        int32_t bgm_s = 0;
        if (!muted || g_mute_env > 0) {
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
                bgm_s = (g_adpcm_pred * 3) >> 2;
                g_adpcm_pos++;
                if (g_adpcm_pos >= g_track->total_samples && g_track->loops) {
                    g_adpcm_pos  = g_track->loop_start;
                    g_adpcm_pred = g_track->loop_pred;
                    g_adpcm_step = g_track->loop_step;
                }
            }
        }

        if (g_mute_env < target_env) { g_mute_env += 4; if (g_mute_env > target_env) g_mute_env = target_env; }
        else if (g_mute_env > target_env) { g_mute_env -= 4; if (g_mute_env < target_env) g_mute_env = target_env; }

        int32_t sample = (bgm_s * g_mute_env) >> 8;

        // SFX always mix cleanly (even during pause / BGM OFF!)
        for (int s = 0; s < 4; ++s) {
            if (sfx[s].data && sfx[s].pos < sfx[s].len) {
                sample += sfx[s].data[sfx[s].pos++];
            }
        }

        if (switched && i < 32) {
            sample += (prev_step * (32 - i)) >> 5;
        }
        if (sample == 0) {
            // Inaudible +/-1 LSB keep-alive (-97 dBFS @ LOUT2=0x1A): keeps DAC/3.5mm output awake with 0 pop & 0 hiss!
            sample = (i & 1) ? 1 : -1;
        }
        if (sample > 32767) sample = 32767;
        if (sample < -32768) sample = -32768;
        out[i] = (int16_t)sample;
        g_last_out = sample;
    }

    portENTER_CRITICAL(&g_sfx_mux);
    for (int s = 0; s < 4; ++s) {
        if (g_sfx[s].data == sfx[s].data && g_sfx[s].pos <= sfx[s].pos) {
            g_sfx[s].pos = sfx[s].pos;
            if (g_sfx[s].pos >= g_sfx[s].len) g_sfx[s].data = nullptr;
        }
    }
    portEXIT_CRITICAL(&g_sfx_mux);
}

void DrMarioAudio::audio_task_fn(void* arg) {
    DrMarioAudio* self = (DrMarioAudio*)arg;
    int buf_idx = 2;
    while (true) {
        while (M5.Speaker.isPlaying(0) >= 2) {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        self->render_chunk(g_pcm_buf[buf_idx], CHUNK_SAMPLES);
        M5.Speaker.playRaw(g_pcm_buf[buf_idx], CHUNK_SAMPLES, NES_ADPCM_RATE, false, 1, 0, false);
        buf_idx = (buf_idx + 1) & (RING_BUFFERS - 1);
    }
}
