#pragma once
#include <stdint.h>
#include <stdbool.h>

static constexpr int BOARD_W = 8;
static constexpr int BOARD_H = 16;

enum PillColor : uint8_t {
    COLOR_RED    = 0,
    COLOR_YELLOW = 1,
    COLOR_BLUE   = 2,
    COLOR_NONE   = 3,
};

enum CellType : uint8_t {
    CELL_EMPTY = 0,
    CELL_VIRUS,
    CELL_PILL_SINGLE,
    CELL_PILL_LEFT,
    CELL_PILL_RIGHT,
    CELL_PILL_TOP,
    CELL_PILL_BOTTOM,
    CELL_CLEARING,
};

struct Cell {
    CellType  type  = CELL_EMPTY;
    PillColor color = COLOR_NONE;
};

enum SpeedSetting : uint8_t {
    SPEED_LOW = 0,
    SPEED_MED = 1,
    SPEED_HI  = 2,
};

enum MusicTrack : uint8_t {
    MUSIC_FEVER = 0,
    MUSIC_CHILL = 1,
    MUSIC_OFF   = 2,
};

enum StyleMode : uint8_t {
    STYLE_NES  = 0,
    STYLE_SNES = 1,
};

enum GameState : uint8_t {
    STATE_TITLE = 0,
    STATE_OPTIONS,
    STATE_THROWING,
    STATE_PLAYING,
    STATE_CLEARING,
    STATE_FALLING,
    STATE_PAUSED,
    STATE_STAGE_CLEAR,
    STATE_INTERMISSION,
    STATE_GAME_OVER,
};

enum SoundEvent : uint8_t {
    SFX_NONE = 0,
    SFX_MOVE,
    SFX_ROTATE,
    SFX_LAND,
    SFX_CLEAR,
    SFX_VIRUS_CLEAR,
    SFX_VIRUS_EXTINCT,
    SFX_SPEED_UP,
    SFX_GARBAGE,
    SFX_FALL,
    SFX_STAGE_CLEAR,
    SFX_GAME_OVER,
    SFX_MENU_TICK,
    SFX_MENU_START,
};

struct ActiveCapsule {
    int       x;          // pivot column (left or bottom cell)
    int       y;          // pivot row (0 = top, 15 = bottom)
    bool      vertical;   // false: (x,y) & (x+1,y); true: (x,y) & (x,y-1)
    PillColor c1;         // color at pivot (left if horiz, bottom if vert)
    PillColor c2;         // color at second (right if horiz, top if vert)
};

struct ActionPresses {
    bool hard_drop = false;
    bool rot_cw = false;
    bool rot_ccw = false;
    bool pause = false;
};

struct InputState {
    bool left       = false;
    bool right      = false;
    bool down       = false;
    bool hard_drop  = false;
    bool rot_cw     = false;
    bool rot_ccw    = false;
    bool pause      = false;
    ActionPresses pressed;
};

// Callback for sound effects
typedef void (*SfxCallback)(SoundEvent ev, int combo_level);

class DrMarioGame {
public:
    Cell          board[BOARD_H][BOARD_W];
    ActiveCapsule active;
    PillColor     next_c1 = COLOR_RED;
    PillColor     next_c2 = COLOR_BLUE;

    GameState     state       = STATE_TITLE;
    GameState     pre_pause_state = STATE_PLAYING;
    int           level       = 0;        // 0..99
    SpeedSetting  speed       = SPEED_MED;
    MusicTrack    music_track = MUSIC_FEVER;
    StyleMode     art_style   = STYLE_NES;
    StyleMode     audio_style = STYLE_NES;

    uint32_t      score       = 0;
    uint32_t      top_score   = 10000;
    int           virus_count = 0;
    int           virus_by_color[3] = {0, 0, 0};
    int           pills_dropped = 0;
    int           chain_combo   = 0;

    // Animation & timing counters (in 60Hz frames)
    uint32_t      frame_count   = 0;
    int           state_timer   = 0;
    int           gravity_timer = 0;
    int           das_dir       = 0;      // -1 left, 0 none, +1 right
    int           das_timer     = 0;
    int           soft_drop_timer = 0;
    int           throw_frame   = 0;      // legacy counter (mirrors throw_idx)
    int           throw_idx     = 0;      // exact NES $7D index into $A41B/$A435
    int           throw_rot     = 0;      // exact NES $A2 CCW spin (0..3)
    int           dr_pose       = 0;      // exact NES $7E pose (0=hold, 1=raise, 2=release)
    int           virus_shock_timer = 0;  // legacy aggregate timer
    int           land_bounce_timer = 0;  // 3-frame visual +1px OAM landing pop for Hard Drop
    int           land_bounce_r[2]  = {-1, -1};
    int           land_bounce_c[2]  = {-1, -1};

    // Exact NES big virus state machine ($75-$7A, $3E, $7B) indexed by PillColor (0=Red, 1=Yellow, 2=Blue)
    // state: 0=dance, 1=bounce ($A24B), 2=shocked (160f), 3=poof (5f), 4=gone
    int           big_virus_state[3] = {0, 0, 0};
    int           big_virus_timer[3] = {0, 0, 0};
    int           big_virus_orbit    = 0; // $3E (0..63)
    int           big_virus_anim     = 0; // $7B (0..3 -> dance frames 0,1,0,2)
    int           big_virus_tick     = 0; // $067F divider

    // Edge-triggered button latches
    bool          prev_rot_cw    = false;
    bool          prev_rot_ccw   = false;
    bool          prev_hard_drop = false;
    bool          prev_pause     = false;

    SfxCallback   on_sfx = nullptr;

    void init(uint32_t saved_top_score);
    void start_new_game();
    void start_level(int lvl);
    void update(const InputState& in);

    // Helper for ghost piece preview (where active capsule would land)
    int get_ghost_y() const;
    int get_gravity_frames() const;
    void get_throw_pos(int& out_x, int& out_y) const;
    void get_big_virus_pos(int color, int& out_x, int& out_y) const;

    // Exact NES 16-bit LFSR state ($17/$18) — exposed for deterministic E2E testing
    uint8_t       rng0 = 0x89;
    uint8_t       rng1 = 0x88;
    uint8_t       capsule_seq[128];
    uint8_t       capsule_idx = 0;

    // Exact NES 2P VS state ($8F combo match count, $A9-$AC match colors, $98 pending garbage)
    bool          two_player_mode = false;
    int           combo_matches   = 0;
    PillColor     combo_colors[4] = { COLOR_RED, COLOR_RED, COLOR_RED, COLOR_RED };
    int           outgoing_garbage = 0;
    PillColor     outgoing_garbage_colors[4] = { COLOR_RED, COLOR_RED, COLOR_RED, COLOR_RED };
    int           pending_garbage = 0;
    PillColor     pending_garbage_colors[4] = { COLOR_RED, COLOR_RED, COLOR_RED, COLOR_RED };

    // Intermission / Level 20 Ending & Title Attract-Mode Demo state
    int           intermission_stage = 0; // 5, 10, 15, or 20 (Ending)
    int           intermission_timer = 0;
    bool          demo_mode          = false;
    int           demo_timer         = 0;
    int           demo_target_x      = 3;
    int           demo_target_rot    = 0;
    int           demo_plan_pill     = -1;

    bool should_trigger_intermission() const {
        return !demo_mode && speed != SPEED_LOW &&
               (level == 5 || level == 10 || level == 15 || level == 20);
    }
    void start_intermission();
    void start_demo();
    InputState compute_demo_input();

    void nes_lfsr_step();
    void generate_capsule_sequence();
    void start_2p_round(int lvl, SpeedSetting spd, const uint8_t shared_seq[128], const Cell (*copy_board)[BOARD_W]);
    void receive_garbage(int count, const PillColor colors[4]);
    void recount_viruses();
    void emit_sfx(SoundEvent ev, int combo = 0);

private:
    void clear_board();
    void generate_viruses(int lvl);
    void spawn_next_capsule();

    bool can_place(int x, int y, bool vertical) const;
    bool try_move(int dx, int dy);
    bool try_rotate(bool cw, bool holding_left = false);
    void lock_capsule();

    int  find_and_mark_matches();
    void clear_marked_cells();
    bool step_cascade_gravity();
};

// Exact NES 2P VS Match Coordinator ($9CAB, $9C03, $9C1B, $9552, $B283)
class DrMario2P {
public:
    DrMarioGame  p[2];
    int          crowns[2]    = { 0, 0 };  // $031E / $039E (first to 3 wins match!)
    int          round_winner = -1;        // -1=playing, 0=P1, 1=P2, 2=draw
    bool         match_over   = false;
    bool         paused       = false;
    uint32_t     frame_count  = 0;

    void start_match(int lvl1, SpeedSetting spd1, int lvl2, SpeedSetting spd2,
                     MusicTrack mus, StyleMode aud, SfxCallback sfx_cb = nullptr);
    void start_round();
    void update(const InputState& in1, const InputState& in2);
};
