#pragma once
#include <stdint.h>
#include "drmario_game.h"

enum BgmId : uint8_t {
    BGM_NONE = 0,
    BGM_TITLE,
    BGM_SELECT,
    BGM_FEVER,
    BGM_CHILL,
    BGM_CLEAR_FEVER,
    BGM_CLEAR_CHILL,
    BGM_GAME_OVER,
    BGM_VS_WIN,
    BGM_INTERMISSION,
    BGM_ENDING,
};

enum AudioOutMode : uint8_t {
    AUDIO_AUTO = 0,
    AUDIO_SPEAKER = 1,
    AUDIO_HEADPHONE = 2,
};

class DrMarioAudio {
public:
    void init();
    void set_bgm(BgmId bgm);
    void set_style(StyleMode style);
    void set_muted(bool muted);
    void play_sfx(SoundEvent ev, int combo_level = 0);
    void set_volume(uint8_t vol);
    void set_audio_out_mode(AudioOutMode mode);
    bool is_headphone_connected() const;
    void poll_headphone_jack(); // Auto-switch internal speaker vs 3.5mm jack

private:
    static void audio_task_fn(void* arg);
    void render_chunk(int16_t* out, int count);
};
