#include "drmario_game.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include <esp_timer.h>
#else
#include <chrono>
static inline int64_t esp_timer_get_time() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}
#endif

// =========================================================================
// 100% Bit-Exact Tables Extracted Directly from NES Dr. Mario PRG ROM
// =========================================================================

// Exact NES gravity speed table ($A7AF): frames per row drop
// LOW starts at index 15 (39f), MED at 25 (19f), HI at 31 (13f), +1 every 10 capsules dropped!
static const uint8_t NES_GRAVITY_TABLE[55] = {
    69, 67, 65, 63, 61, 59, 57, 55, 53, 51,
    49, 47, 45, 43, 41, 39, 37, 35, 33, 31,
    29, 27, 25, 23, 21, 19, 18, 17, 16, 15,
    14, 13, 12, 11, 10,  9,  9,  8,  8,  7,
     7,  6,  6,  5,  5,  5,  5,  5,  5,  5,
     5,  5,  5,  5,  5
};
static const int NES_SPEED_BASE_IDX[3] = { 15, 25, 31 }; // LOW=39f, MED=19f, HI=13f

// Exact NES max virus height from bottom ($A3F8, level 0..23)
static const uint8_t NES_MAX_HEIGHT[24] = {
     9,  9,  9,  9,  9,  9,  9,  9,  9,  9,
     9,  9,  9,  9,  9, 10, 10, 11, 11, 12,
    12, 12, 12, 12
};

// Exact NES 4th-virus extra color lookup table ($A807)
// ROM color encoding: 0 = YELLOW, 1 = RED, 2 = BLUE
static const uint8_t NES_EXTRA_COLOR[16] = {
    0, 1, 2, 2, 1, 0, 0, 1, 2, 2, 1, 0, 0, 1, 2, 1
};

// Exact NES 9-entry capsule color pair tables ($A817 left, $A820 right)
static const uint8_t NES_CAPSULE_LEFT[9]  = { 0, 0, 0, 1, 1, 1, 2, 2, 2 };
static const uint8_t NES_CAPSULE_RIGHT[9] = { 0, 1, 2, 0, 1, 2, 0, 1, 2 };

// Exact NES capsule throw trajectory tables ($A41B X + pose markers $F0/$F1/$F2 + $FF end, $A435 Y)
static const uint8_t NES_THROW_X[26] = {
    190, 0xF1, 190, 188, 184, 180, 0xF2, 176, 172, 168, 164, 160, 158,
    152, 148, 144, 140, 136, 132, 128, 124, 122, 120, 0xF0, 120, 0xFF
};
static const uint8_t NES_THROW_Y[26] = {
     69,    0,  64,  54,  46,  39,    0,  33,  30,  27,  25,  24,  24,
     26,   28,  31,  35,  40,  45,  52,  60,  67,  74,    0,  79, 248
};

// Exact NES big virus shocked jump/bounce Y-offset table ($A24B, 12 frames: jumps up 16px then lands)
static const int8_t NES_VIRUS_BOUNCE_DY[12] = {
    -4, -8, -12, -14, -15, -16, -15, -14, -12, -8, -4, 0
};

// Exact NES 64-point magnifying glass big virus orbit tables ($A139 X, $A1B9 Y)
// ROM Yellow ($75) = orbit+0, Red ($76) = orbit+21 ($A14E), Blue ($77) = orbit+42 ($A163)
static const uint8_t NES_VIRUS_ORBIT_X[64] = {
    32, 34, 36, 37, 39, 40, 42, 43, 44, 45, 46, 47, 47, 47, 48, 48,
    48, 48, 48, 47, 47, 47, 46, 45, 44, 43, 42, 40, 39, 37, 36, 34,
    32, 30, 28, 27, 25, 24, 22, 21, 20, 19, 18, 17, 17, 17, 16, 16,
    16, 16, 16, 17, 17, 17, 18, 19, 20, 21, 22, 24, 25, 27, 28, 30
};
static const uint8_t NES_VIRUS_ORBIT_Y[64] = {
    175, 175, 174, 174, 173, 172, 171, 170, 168, 167, 165, 163, 162, 160, 158, 157,
    155, 153, 152, 150, 148, 147, 145, 143, 142, 140, 139, 138, 137, 136, 136, 135,
    135, 135, 136, 136, 137, 138, 139, 140, 142, 143, 145, 147, 148, 150, 152, 153,
    155, 157, 158, 160, 162, 163, 165, 167, 168, 170, 171, 172, 173, 174, 174, 175
};

// Map ROM color (0=Yellow, 1=Red, 2=Blue) <-> our PillColor enum (0=Red, 1=Yellow, 2=Blue)
static inline PillColor rom_to_pill_color(uint8_t rom_c) {
    if (rom_c == 0) return COLOR_YELLOW;
    if (rom_c == 1) return COLOR_RED;
    return COLOR_BLUE;
}
static inline uint8_t pill_to_rom_color(PillColor c) {
    if (c == COLOR_YELLOW) return 0;
    if (c == COLOR_RED)    return 1;
    if (c == COLOR_BLUE)   return 2;
    return 3;
}

static const int SCORE_BASE_BY_VIRUS[6] = { 100, 200, 400, 800, 1600, 3200 };

// Exact 6502 Nintendo 16-bit LFSR (sub_B78B at $17/$18)
void DrMarioGame::nes_lfsr_step() {
    uint8_t bit = ((rng0 & 0x02) ^ (rng1 & 0x02)) ? 1 : 0;
    uint8_t c0  = rng0 & 1;
    rng0 = (uint8_t)((rng0 >> 1) | (bit << 7));
    rng1 = (uint8_t)((rng1 >> 1) | (c0  << 7));
}

// Exact 6502 128-capsule ring buffer generator (sub_82B0 -> $0780..$07FF)
void DrMarioGame::generate_capsule_sequence() {
    uint8_t acc = 0;
    for (int i = 127; i >= 0; --i) {
        nes_lfsr_step();
        acc = (uint8_t)(acc + (rng0 & 0x0F));
        while (acc >= 9) acc -= 9;
        capsule_seq[i] = acc;
    }
    capsule_idx = 0;
}

void DrMarioGame::emit_sfx(SoundEvent ev, int combo) {
    if (on_sfx) on_sfx(ev, combo);
}

void DrMarioGame::init(uint32_t saved_top_score) {
    uint64_t t = (uint64_t)esp_timer_get_time();
    rng0 = (uint8_t)((t & 0xFF) ^ 0x89);
    rng1 = (uint8_t)(((t >> 8) & 0xFF) ^ 0x88);
    if (rng0 == 0 && rng1 == 0) { rng0 = 0x89; rng1 = 0x88; }

    top_score = saved_top_score > 10000 ? saved_top_score : 10000;
    score = 0;
    level = 0;
    speed = SPEED_MED;
    music_track = MUSIC_FEVER;
    art_style = STYLE_NES;
    audio_style = STYLE_NES;
    state = STATE_TITLE;
    clear_board();
    generate_capsule_sequence();
    uint8_t pair = capsule_seq[capsule_idx++ & 127];
    next_c1 = rom_to_pill_color(NES_CAPSULE_LEFT[pair]);
    next_c2 = rom_to_pill_color(NES_CAPSULE_RIGHT[pair]);
}

void DrMarioGame::clear_board() {
    for (int r = 0; r < BOARD_H; ++r) {
        for (int c = 0; c < BOARD_W; ++c) {
            board[r][c] = { CELL_EMPTY, COLOR_NONE };
        }
    }
    virus_count = 0;
    virus_by_color[0] = virus_by_color[1] = virus_by_color[2] = 0;
}

void DrMarioGame::recount_viruses() {
    virus_count = 0;
    virus_by_color[0] = virus_by_color[1] = virus_by_color[2] = 0;
    for (int r = 0; r < BOARD_H; ++r) {
        for (int c = 0; c < BOARD_W; ++c) {
            if (board[r][c].type == CELL_VIRUS && board[r][c].color < 3) {
                virus_count++;
                virus_by_color[board[r][c].color]++;
            }
        }
    }
}

// Exact 6502 Virus Generator (sub_9D19):
// - Picks row_from_bottom = rng0 & 0x0F <= NES_MAX_HEIGHT[lvl]
// - Picks col = rng1 & 0x07 -> linear pos = (15 - row_from_bottom)*8 + col
// - Picks color = remaining & 3; if 3 -> NES_EXTRA_COLOR[rng1 & 0x0F]
// - Scans forward from pos if occupied or if all 3 colors exist at distance-2 neighbors
// - Cycles color down if current color conflicts with any distance-2 neighbor
void DrMarioGame::generate_viruses(int lvl) {
    clear_board();
    int clamped = lvl < 0 ? 0 : (lvl > 23 ? 23 : lvl);
    int remaining = 4 * (clamped + 1);
    if (remaining > 84) remaining = 84;
    uint8_t max_h = NES_MAX_HEIGHT[clamped];

    int guard = 0;
    while (remaining > 0 && guard < 20000) {
        guard++;
        uint8_t row_from_bottom = 0;
        do {
            nes_lfsr_step();
            row_from_bottom = rng0 & 0x0F;
        } while (row_from_bottom > max_h);

        int row = 15 - (int)row_from_bottom;
        int col = (int)(rng1 & 0x07);
        int pos = row * 8 + col;

        uint8_t rom_col = (uint8_t)(remaining & 3);
        if (rom_col == 3) {
            nes_lfsr_step();
            rom_col = NES_EXTRA_COLOR[rng1 & 0x0F];
        }

        // Linear scan forward from pos to 127
        while (pos < 128) {
            int r = pos >> 3;
            int c = pos & 7;
            if (board[r][c].type != CELL_EMPTY) {
                pos++;
                continue;
            }

            // Build 3-bit mask of ROM colors at distance-2 neighbors (up, down, left, right)
            uint8_t used_mask = 0;
            auto check_cell = [&](int nr, int nc) {
                if (nr >= 0 && nr < BOARD_H && nc >= 0 && nc < BOARD_W && board[nr][nc].type != CELL_EMPTY) {
                    uint8_t rc = pill_to_rom_color(board[nr][nc].color);
                    if (rc < 3) used_mask |= (uint8_t)(1u << rc);
                }
            };
            check_cell(r - 2, c);
            check_cell(r + 2, c);
            if (c >= 2) check_cell(r, c - 2);
            if (c <= 5) check_cell(r, c + 2);

            if (used_mask == 0x07) {
                pos++;
                continue;
            }

            // Cycle color down (2 -> 1 -> 0 -> 2) until non-conflicting
            while (used_mask & (1u << rom_col)) {
                rom_col = (rom_col == 0) ? 2 : (uint8_t)(rom_col - 1);
            }

            board[r][c].type  = CELL_VIRUS;
            board[r][c].color = rom_to_pill_color(rom_col);
            remaining--;
            break;
        }
    }
    recount_viruses();
}

void DrMarioGame::start_new_game() {
    score = 0;
    start_level(level);
}

void DrMarioGame::start_level(int lvl) {
    two_player_mode = false;
    combo_matches = 0;
    outgoing_garbage = 0;
    pending_garbage = 0;
    level = lvl < 0 ? 0 : (lvl > 99 ? 99 : lvl);
    pills_dropped = 0;
    chain_combo = 0;
    das_dir = 0;
    das_timer = 0;
    soft_drop_timer = 0;
    virus_shock_timer = 0;
    land_bounce_timer = 0;
    land_bounce_r[0] = land_bounce_r[1] = -1;
    land_bounce_c[0] = land_bounce_c[1] = -1;
    prev_rot_cw = prev_rot_ccw = prev_hard_drop = prev_pause = false;
    for (int i = 0; i < 3; ++i) {
        big_virus_state[i] = 0;
        big_virus_timer[i] = 0;
    }
    big_virus_orbit = 0;
    big_virus_anim  = 0;
    big_virus_tick  = 0;
    dr_pose = 0;
    throw_idx = 0;
    throw_rot = 0;
    generate_capsule_sequence();
    generate_viruses(level);
    for (int i = 0; i < 3; ++i) {
        if (virus_by_color[i] == 0) big_virus_state[i] = 4;
    }
    uint8_t pair = capsule_seq[capsule_idx++ & 127];
    next_c1 = rom_to_pill_color(NES_CAPSULE_LEFT[pair]);
    next_c2 = rom_to_pill_color(NES_CAPSULE_RIGHT[pair]);
    spawn_next_capsule();
}

void DrMarioGame::start_intermission() {
    intermission_stage = level;
    intermission_timer = 0;
    state_timer = 0;
    state = STATE_INTERMISSION;
}

void DrMarioGame::start_demo() {
    demo_mode = true;
    demo_timer = 0;
    demo_plan_pill = -1;
    level = 0;
    speed = SPEED_MED;
    music_track = MUSIC_FEVER;
    score = 0;
    start_level(0);
}

InputState DrMarioGame::compute_demo_input() {
    InputState in;
    if (!demo_mode || state != STATE_PLAYING) return in;

    // Re-plan target column & rotation once per newly spawned capsule
    if (demo_plan_pill != pills_dropped) {
        demo_plan_pill = pills_dropped;
        int best_score = -100000;
        int best_x = 3, best_rot = 0;

        for (int rot = 0; rot < 4; ++rot) {
            bool vert = (rot & 1) != 0;
            PillColor c1 = active.c1, c2 = active.c2;
            bool cur_v = active.vertical;
            for (int k = 0; k < rot; ++k) {
                if (!cur_v) { cur_v = true; PillColor t = c1; c1 = c2; c2 = t; }
                else        { cur_v = false; }
            }
            int max_x = vert ? (BOARD_W - 1) : (BOARD_W - 2);
            for (int tx = 0; tx <= max_x; ++tx) {
                int ty = 0;
                while (ty + 1 < BOARD_H && can_place(tx, ty + 1, vert)) ty++;
                if (!can_place(tx, ty, vert)) continue;

                int sc = ty * 6;
                auto eval_cell = [&](int cx, int cy, PillColor col) {
                    if (cy < 0 || cy >= BOARD_H || cx < 0 || cx >= BOARD_W) return;
                    int same_v = 1, same_h = 1;
                    for (int r = cy + 1; r < BOARD_H && board[r][cx].type != CELL_EMPTY && board[r][cx].color == col; ++r) {
                        same_v++;
                        if (board[r][cx].type == CELL_VIRUS) sc += 30;
                    }
                    for (int c = cx - 1; c >= 0 && board[cy][c].type != CELL_EMPTY && board[cy][c].color == col; --c) {
                        same_h++;
                        if (board[cy][c].type == CELL_VIRUS) sc += 25;
                    }
                    for (int c = cx + 1; c < BOARD_W && board[cy][c].type != CELL_EMPTY && board[cy][c].color == col; ++c) {
                        same_h++;
                        if (board[cy][c].type == CELL_VIRUS) sc += 25;
                    }
                    if (same_v >= 4 || same_h >= 4) sc += 250;
                    else if (same_v == 3 || same_h == 3) sc += 55;
                    else if (same_v == 2 || same_h == 2) sc += 18;
                };
                if (!vert) {
                    eval_cell(tx, ty, c1);
                    eval_cell(tx + 1, ty, c2);
                    if (c1 == c2) sc += 15;
                } else {
                    eval_cell(tx, ty, c1);
                    eval_cell(tx, ty - 1, c2);
                    if (c1 == c2) sc += 15;
                }
                if (sc > best_score) {
                    best_score = sc;
                    best_x = tx;
                    best_rot = rot;
                }
            }
        }
        demo_target_x = best_x;
        demo_target_rot = best_rot;
    }

    if (demo_target_rot > 0 && (frame_count % 8) == 0) {
        in.rot_cw = true;
        demo_target_rot--;
    } else if (active.x < demo_target_x && (frame_count % 6) == 0) {
        in.right = true;
    } else if (active.x > demo_target_x && (frame_count % 6) == 0) {
        in.left = true;
    } else if (demo_target_rot == 0 && active.x == demo_target_x && active.y >= 1) {
        in.down = true;
    }
    return in;
}

void DrMarioGame::spawn_next_capsule() {
    // Exact NES 2P sub_9C1B ($9C1B..$9CAA): drop pending opponent garbage at row 0 before spawning!
    if (two_player_mode && pending_garbage >= 2) {
        int n = pending_garbage > 4 ? 4 : pending_garbage;
        int cols[4] = {0, 0, 0, 0};
        if (n == 2) {
            int c0 = (int)(frame_count & 3);
            cols[0] = c0; cols[1] = c0 + 4;
        } else if (n == 3) {
            int c0 = (int)(frame_count & 3);
            cols[0] = c0; cols[1] = c0 + 2; cols[2] = c0 + 4;
        } else {
            int c0 = (int)(frame_count & 1);
            cols[0] = c0; cols[1] = c0 + 2; cols[2] = c0 + 4; cols[3] = c0 + 6;
        }
        for (int k = 0; k < n; ++k) {
            board[0][cols[k]] = { CELL_PILL_SINGLE, pending_garbage_colors[k] };
        }
        pending_garbage = 0;
        state = STATE_FALLING;
        state_timer = 4;
        emit_sfx(SFX_FALL);
        return;
    }

    if (board[0][3].type != CELL_EMPTY || board[0][4].type != CELL_EMPTY) {
        state = STATE_GAME_OVER;
        state_timer = 0;
        emit_sfx(SFX_GAME_OVER);
        return;
    }
    active.x = 3;
    active.y = 0;
    active.vertical = false;
    active.c1 = next_c1;
    active.c2 = next_c2;

    uint8_t pair = capsule_seq[capsule_idx++ & 127];
    next_c1 = rom_to_pill_color(NES_CAPSULE_LEFT[pair]);
    next_c2 = rom_to_pill_color(NES_CAPSULE_RIGHT[pair]);

    gravity_timer = 0;
    throw_frame = 0;
    throw_idx = 0;
    throw_rot = 0;
    dr_pose = 0;
    // Exact NES sub_9FA1 ($9FA4): 2P mode skips Dr. Mario throw animation and spawns immediately!
    state = two_player_mode ? STATE_PLAYING : STATE_THROWING;
}

void DrMarioGame::get_throw_pos(int& out_x, int& out_y) const {
    int idx = throw_idx;
    if (idx < 0) idx = 0;
    if (idx > 24) idx = 24;
    // Skip any pose marker if queried mid-transition
    while (idx < 25 && (NES_THROW_X[idx] & 0xF0) == 0xF0) idx++;
    if (idx >= 25) idx = 24;
    int off = (throw_rot & 1) ? 4 : 0; // exact $88C1..$88D9 vertical centering (+4,+4)
    out_x = (int)NES_THROW_X[idx] + off;
    out_y = (int)NES_THROW_Y[idx] + 1 + off; // NES OAM Y+1
}

void DrMarioGame::get_big_virus_pos(int color, int& out_x, int& out_y) const {
    // PillColor: 0=Red (ROM $76, +21), 1=Yellow (ROM $75, +0), 2=Blue (ROM $77, +42)
    static const int ORBIT_OFFSET[3] = { 21, 0, 42 };
    int c = (color >= 0 && color < 3) ? color : 0;
    int idx = (big_virus_orbit + ORBIT_OFFSET[c]) & 63;
    out_x = (int)NES_VIRUS_ORBIT_X[idx];
    out_y = (int)NES_VIRUS_ORBIT_Y[idx];
    if (big_virus_state[c] == 1) {
        int ti = big_virus_timer[c];
        if (ti >= 1 && ti <= 12) {
            out_y += NES_VIRUS_BOUNCE_DY[ti - 1];
        }
    }
}

int DrMarioGame::get_gravity_frames() const {
    int idx = NES_SPEED_BASE_IDX[speed] + (pills_dropped / 10);
    if (idx >= 55) idx = 54;
    return NES_GRAVITY_TABLE[idx];
}

bool DrMarioGame::can_place(int x, int y, bool vertical) const {
    auto cell_free = [&](int cx, int cy) -> bool {
        if (cx < 0 || cx >= BOARD_W || cy >= BOARD_H) return false;
        if (cy < 0) return true;
        return board[cy][cx].type == CELL_EMPTY;
    };
    if (!vertical) {
        return cell_free(x, y) && cell_free(x + 1, y);
    } else {
        return cell_free(x, y) && cell_free(x, y - 1);
    }
}

bool DrMarioGame::try_move(int dx, int dy) {
    int nx = active.x + dx;
    int ny = active.y + dy;
    if (can_place(nx, ny, active.vertical)) {
        active.x = nx;
        active.y = ny;
        return true;
    }
    return false;
}

bool DrMarioGame::try_rotate(bool cw, bool holding_left) {
    bool new_vert = !active.vertical;
    PillColor nc1 = active.c1;
    PillColor nc2 = active.c2;

    if (!active.vertical) {
        if (cw) {
            nc1 = active.c2;
            nc2 = active.c1;
        }
    } else {
        if (!cw) {
            nc1 = active.c2;
            nc2 = active.c1;
        }
    }

    if (can_place(active.x, active.y, new_vert)) {
        // Exact NES sub_8E70 ($8E7B..$8E8A): when rotating vert -> horiz while holding Left,
        // shift 1 column left if free!
        if (!new_vert && holding_left && can_place(active.x - 1, active.y, new_vert)) {
            active.x -= 1;
        }
        active.vertical = new_vert;
        active.c1 = nc1;
        active.c2 = nc2;
        emit_sfx(SFX_ROTATE);
        return true;
    }
    // Authentic NES left wall-kick when rotating vertical -> horizontal
    if (!new_vert && can_place(active.x - 1, active.y, new_vert)) {
        active.x -= 1;
        active.vertical = new_vert;
        active.c1 = nc1;
        active.c2 = nc2;
        emit_sfx(SFX_ROTATE);
        return true;
    }
    return false;
}

int DrMarioGame::get_ghost_y() const {
    int gy = active.y;
    while (can_place(active.x, gy + 1, active.vertical)) {
        gy++;
    }
    return gy;
}

void DrMarioGame::lock_capsule() {
    if (!active.vertical) {
        if (active.y >= 0 && active.y < BOARD_H) {
            board[active.y][active.x]     = { CELL_PILL_LEFT,  active.c1 };
            board[active.y][active.x + 1] = { CELL_PILL_RIGHT, active.c2 };
        }
    } else {
        if (active.y >= 0 && active.y < BOARD_H) {
            board[active.y][active.x] = { CELL_PILL_BOTTOM, active.c1 };
        }
        if (active.y - 1 >= 0 && active.y - 1 < BOARD_H) {
            board[active.y - 1][active.x] = { CELL_PILL_TOP, active.c2 };
        } else if (active.y >= 0 && active.y < BOARD_H) {
            board[active.y][active.x].type = CELL_PILL_SINGLE;
        }
    }
    pills_dropped++;
    chain_combo = 0;
    combo_matches = 0;
    emit_sfx(SFX_LAND);
    if ((pills_dropped % 10) == 0 && (pills_dropped / 10) <= 49) {
        emit_sfx(SFX_SPEED_UP); // Exact NES $8F4A: $06F1 = 0x06 every 10 capsules (cap $31)
    }

    int cleared = find_and_mark_matches();
    if (cleared > 0) {
        state = STATE_CLEARING;
        state_timer = 20; // Exact NES 20-frame clear flash
    } else {
        spawn_next_capsule();
    }
}

int DrMarioGame::find_and_mark_matches() {
    bool mark[BOARD_H][BOARD_W];
    memset(mark, 0, sizeof(mark));

    for (int r = 0; r < BOARD_H; ++r) {
        int c = 0;
        while (c < BOARD_W) {
            PillColor col = board[r][c].color;
            if (board[r][c].type == CELL_EMPTY || col == COLOR_NONE) { c++; continue; }
            int end = c + 1;
            while (end < BOARD_W && board[r][end].type != CELL_EMPTY && board[r][end].color == col) end++;
            if (end - c >= 4) {
                for (int k = c; k < end; ++k) mark[r][k] = true;
                // Exact NES sub_945B: record match count ($8F) & color ($A9..$AC) for 2P garbage
                if (combo_matches < 4) combo_colors[combo_matches] = col;
                combo_matches++;
            }
            c = end;
        }
    }

    for (int c = 0; c < BOARD_W; ++c) {
        int r = 0;
        while (r < BOARD_H) {
            PillColor col = board[r][c].color;
            if (board[r][c].type == CELL_EMPTY || col == COLOR_NONE) { r++; continue; }
            int end = r + 1;
            while (end < BOARD_H && board[end][c].type != CELL_EMPTY && board[end][c].color == col) end++;
            if (end - r >= 4) {
                for (int k = r; k < end; ++k) mark[k][c] = true;
                if (combo_matches < 4) combo_colors[combo_matches] = col;
                combo_matches++;
            }
            r = end;
        }
    }

    int total_marked = 0;
    int viruses_cleared = 0;
    bool cleared_color[3] = { false, false, false };

    for (int r = 0; r < BOARD_H; ++r) {
        for (int c = 0; c < BOARD_W; ++c) {
            if (mark[r][c]) {
                if (board[r][c].type == CELL_VIRUS) {
                    viruses_cleared++;
                    if (board[r][c].color < 3) cleared_color[board[r][c].color] = true;
                }
                CellType t = board[r][c].type;
                if (t == CELL_PILL_LEFT && c + 1 < BOARD_W && !mark[r][c + 1]) {
                    board[r][c + 1].type = CELL_PILL_SINGLE;
                } else if (t == CELL_PILL_RIGHT && c - 1 >= 0 && !mark[r][c - 1]) {
                    board[r][c - 1].type = CELL_PILL_SINGLE;
                } else if (t == CELL_PILL_TOP && r + 1 < BOARD_H && !mark[r + 1][c]) {
                    board[r + 1][c].type = CELL_PILL_SINGLE;
                } else if (t == CELL_PILL_BOTTOM && r - 1 >= 0 && !mark[r - 1][c]) {
                    board[r - 1][c].type = CELL_PILL_SINGLE;
                }
                board[r][c].type = CELL_CLEARING;
                total_marked++;
            }
        }
    }

    if (total_marked > 0) {
        if (viruses_cleared > 0) {
            int mult = (int)speed + 1;
            int added = 0;
            for (int i = 0; i < viruses_cleared; ++i) {
                int idx = chain_combo;
                if (idx > 5) idx = 5;
                added += SCORE_BASE_BY_VIRUS[idx] * mult;
                chain_combo++;
            }
            score += (uint32_t)added;
            if (score > 9999900u) score = 9999900u; // exact NES 6-digit BCD cap ($907A..$9081)
            if (score > top_score) top_score = score;
            virus_shock_timer = 160;
            for (int c = 0; c < 3; ++c) {
                if (cleared_color[c] && big_virus_state[c] < 3) {
                    big_virus_state[c] = 1; // Trigger exact NES $A24B 16px upward jump/bounce!
                    big_virus_timer[c] = 0;
                }
            }
            emit_sfx(SFX_VIRUS_CLEAR, chain_combo);
        } else {
            emit_sfx(SFX_CLEAR, chain_combo);
        }
    }

    return total_marked;
}

void DrMarioGame::clear_marked_cells() {
    for (int r = 0; r < BOARD_H; ++r) {
        for (int c = 0; c < BOARD_W; ++c) {
            if (board[r][c].type == CELL_CLEARING) {
                board[r][c] = { CELL_EMPTY, COLOR_NONE };
            }
        }
    }
    recount_viruses();
}

bool DrMarioGame::step_cascade_gravity() {
    bool moved_any = false;
    for (int r = BOARD_H - 2; r >= 0; --r) {
        for (int c = 0; c < BOARD_W; ++c) {
            CellType t = board[r][c].type;
            if (t == CELL_EMPTY || t == CELL_VIRUS || t == CELL_CLEARING) continue;

            if (t == CELL_PILL_SINGLE || t == CELL_PILL_BOTTOM) {
                if (board[r + 1][c].type == CELL_EMPTY) {
                    if (t == CELL_PILL_SINGLE) {
                        board[r + 1][c] = board[r][c];
                        board[r][c] = { CELL_EMPTY, COLOR_NONE };
                        moved_any = true;
                    } else if (t == CELL_PILL_BOTTOM) {
                        board[r + 1][c] = board[r][c];
                        if (r - 1 >= 0 && board[r - 1][c].type == CELL_PILL_TOP) {
                            board[r][c] = board[r - 1][c];
                            board[r - 1][c] = { CELL_EMPTY, COLOR_NONE };
                        } else {
                            board[r][c] = { CELL_EMPTY, COLOR_NONE };
                        }
                        moved_any = true;
                    }
                }
            } else if (t == CELL_PILL_LEFT) {
                if (c + 1 < BOARD_W && board[r][c + 1].type == CELL_PILL_RIGHT) {
                    if (board[r + 1][c].type == CELL_EMPTY && board[r + 1][c + 1].type == CELL_EMPTY) {
                        board[r + 1][c]     = board[r][c];
                        board[r + 1][c + 1] = board[r][c + 1];
                        board[r][c]         = { CELL_EMPTY, COLOR_NONE };
                        board[r][c + 1]     = { CELL_EMPTY, COLOR_NONE };
                        moved_any = true;
                    }
                }
            }
        }
    }
    return moved_any;
}

void DrMarioGame::update(const InputState& in) {
    frame_count++;
    // Advance NES LFSR every frame just like the real NES main loop (keeps RNG entropy live!)
    nes_lfsr_step();
    if (virus_shock_timer > 0) virus_shock_timer--;
    if (land_bounce_timer > 0) land_bounce_timer--;

    // Exact NES big virus orbit + bounce ($A24B) + shocked (160f) + vanish poof ($89E4..$8BF4)
    // Runs during Stage Clear too ($9672: jsr $B66E -> $87B2 -> $89E4) so the final virus vanishes!
    if (state == STATE_THROWING || state == STATE_PLAYING || state == STATE_CLEARING ||
        state == STATE_FALLING || state == STATE_STAGE_CLEAR) {
        // Exact NES $DB2D tempo divider ($067E + 1): Fever/Off = 12f, Chill = 14f
        int beat_frames = (music_track == MUSIC_CHILL) ? 14 : 12;
        big_virus_tick++;
        if (big_virus_tick >= beat_frames) {
            big_virus_tick = 0;
            big_virus_anim = (big_virus_anim + 1) & 3;
            bool any_reacting = (big_virus_state[0] >= 1 && big_virus_state[0] <= 3) ||
                                (big_virus_state[1] >= 1 && big_virus_state[1] <= 3) ||
                                (big_virus_state[2] >= 1 && big_virus_state[2] <= 3);
            if (!any_reacting && (big_virus_anim & 1) == 0) {
                big_virus_orbit = (big_virus_orbit + 1) & 63;
            }
        }
        for (int c = 0; c < 3; ++c) {
            if (big_virus_state[c] == 1) {
                big_virus_timer[c]++;
                if (big_virus_timer[c] >= 12) { // $A24B reached 0 -> land & enter shocked state 2
                    big_virus_state[c] = 2;
                    big_virus_timer[c] = 0;
                }
            } else if (big_virus_state[c] == 2) {
                big_virus_timer[c]++;
                if (big_virus_timer[c] >= 160) { // $A0 frames
                    if (virus_by_color[c] == 0) {
                        emit_sfx(SFX_VIRUS_EXTINCT); // Exact NES $8A9E/$8B2D/$8BBC: $06F1 = 0x09
                        big_virus_state[c] = 3;      // 5-frame vanish poof ($33)
                        big_virus_timer[c] = 0;
                    } else {
                        big_virus_state[c] = 0;
                        big_virus_timer[c] = 0;
                    }
                }
            } else if (big_virus_state[c] == 3) {
                big_virus_timer[c]++;
                if (big_virus_timer[c] >= 5) {
                    big_virus_state[c] = 4; // gone
                }
            }
        }
    }

    const bool rot_cw_pressed = in.pressed.rot_cw || (in.rot_cw && !prev_rot_cw);
    const bool rot_ccw_pressed = in.pressed.rot_ccw || (in.rot_ccw && !prev_rot_ccw);
    const bool hard_drop_pressed = in.pressed.hard_drop || (in.hard_drop && !prev_hard_drop);
    const bool pause_pressed = in.pressed.pause || (in.pause && !prev_pause);

    prev_rot_cw    = in.rot_cw;
    prev_rot_ccw   = in.rot_ccw;
    prev_hard_drop = in.hard_drop;
    prev_pause     = in.pause;

    if (state == STATE_PAUSED) {
        if (pause_pressed) {
            state = pre_pause_state;
            emit_sfx(SFX_MENU_START); // Exact NES $8684: $06F1 = 1
        }
        return;
    }

    if ((state == STATE_THROWING || state == STATE_PLAYING ||
         state == STATE_CLEARING || state == STATE_FALLING) && pause_pressed) {
        pre_pause_state = state;
        state = STATE_PAUSED;
        emit_sfx(SFX_MENU_START); // Exact NES $8684: $06F1 = 1
        return;
    }

    if (demo_mode) {
        demo_timer++;
        if (demo_timer >= 1500 || state == STATE_STAGE_CLEAR || state == STATE_GAME_OVER) {
            demo_mode = false;
            state = STATE_TITLE;
            state_timer = 0;
            return;
        }
    }

    switch (state) {
        case STATE_TITLE:
        case STATE_OPTIONS:
        case STATE_STAGE_CLEAR:
        case STATE_GAME_OVER:
            state_timer++;
            break;
        case STATE_INTERMISSION:
            intermission_timer++;
            state_timer++;
            if (intermission_stage < 20 && intermission_timer >= 480) {
                start_level(level < 99 ? level + 1 : 99);
            }
            break;

        case STATE_THROWING:
            // Exact NES sub_9FA1 ($9FAB..$9FF4):
            // LOW speed steps every 2 frames; MED & HI step every 1 frame.
            // $F0/$F1/$F2 set Dr. Mario pose and advance immediately on the same frame!
            if (speed != SPEED_LOW || (frame_count & 1) != 0) {
                while (true) {
                    throw_idx++;
                    throw_frame = throw_idx;
                    uint8_t v = (throw_idx < 26) ? NES_THROW_X[throw_idx] : 0xFF;
                    if (v == 0xFF) {
                        throw_idx = 0;
                        throw_frame = 0;
                        throw_rot = 0;
                        dr_pose = 0;
                        state = STATE_PLAYING;
                        gravity_timer = 0;
                        break;
                    }
                    if ((v & 0xF0) == 0xF0) {
                        dr_pose = v & 0x03; // $F1->1, $F2->2, $F0->0
                        continue;           // jmp $9FBB (same-frame skip)
                    }
                    if ((throw_idx & 1) == 0) {
                        throw_rot = (throw_rot - 1) & 3; // CCW 90-degree spin every 2 steps
                    }
                    break;
                }
            }
            break;

        case STATE_PLAYING: {
            // Exact NES Dr. Mario DAS ($8DCF: 16f initial delay, 6f repeat, $0F charge on wall block)
            int dir = (in.right ? 1 : 0) - (in.left ? 1 : 0);
            if (dir != 0) {
                if (dir != das_dir) {
                    das_dir = dir;
                    das_timer = 0;
                    if (try_move(dir, 0)) emit_sfx(SFX_MOVE);
                    else das_timer = 15; // exact $8E15/$8E36 wall charge
                } else {
                    das_timer++;
                    if (das_timer >= 16 && ((das_timer - 16) % 6 == 0)) {
                        if (try_move(dir, 0)) emit_sfx(SFX_MOVE);
                        else das_timer = 15; // exact $8E15/$8E36 wall charge
                    }
                }
            } else {
                das_dir = 0;
                das_timer = 0;
            }

            if (rot_cw_pressed)  try_rotate(true,  in.left);
            if (rot_ccw_pressed) try_rotate(false, in.left);

            if (hard_drop_pressed) {
                active.y = get_ghost_y();
                // Record cells for 3-frame visual +1px landing pop (matches NES OAM Y+1 snap-up!)
                land_bounce_r[0] = active.y;
                land_bounce_c[0] = active.x;
                if (!active.vertical) {
                    land_bounce_r[1] = active.y;
                    land_bounce_c[1] = active.x + 1;
                } else {
                    land_bounce_r[1] = active.y - 1;
                    land_bounce_c[1] = active.x;
                }
                land_bounce_timer = 3;
                lock_capsule();
                break;
            }

            // Exact NES $8D86..$8D8C: soft-drop ONLY when Down is held alone (no Left/Right)!
            if (in.down && !in.left && !in.right) {
                soft_drop_timer++;
                if (soft_drop_timer >= 2) {
                    soft_drop_timer = 0;
                    gravity_timer = 0;
                    if (!try_move(0, 1)) lock_capsule();
                }
            } else {
                soft_drop_timer = 0;
                gravity_timer++;
                // Exact NES $8DA0 (cmp $92; bcs): drops every (table[idx] + 1) frames!
                if (gravity_timer > get_gravity_frames()) {
                    gravity_timer = 0;
                    if (!try_move(0, 1)) lock_capsule();
                }
            }
            break;
        }

        case STATE_CLEARING:
            state_timer--;
            if (state_timer <= 0) {
                clear_marked_cells();
                if (virus_count == 0) {
                    state = STATE_STAGE_CLEAR;
                    state_timer = 0;
                    emit_sfx(SFX_STAGE_CLEAR);
                } else {
                    state = STATE_FALLING;
                    state_timer = 4;
                }
            }
            break;

        case STATE_FALLING:
            state_timer--;
            if (state_timer <= 0) {
                if (step_cascade_gravity()) {
                    emit_sfx(SFX_FALL);
                    state_timer = 4;
                } else {
                    int cleared = find_and_mark_matches();
                    if (cleared > 0) {
                        state = STATE_CLEARING;
                        state_timer = 20; // Exact NES 20-frame clear flash
                    } else {
                        // Exact NES sub_9C03: if combo_matches >= 2, queue outgoing 2P garbage!
                        if (two_player_mode && combo_matches >= 2) {
                            outgoing_garbage = combo_matches > 4 ? 4 : combo_matches;
                            for (int i = 0; i < outgoing_garbage; ++i) {
                                outgoing_garbage_colors[i] = combo_colors[i];
                            }
                        }
                        combo_matches = 0;
                        spawn_next_capsule();
                    }
                }
            }
            break;

        default:
            break;
    }
}

// =========================================================================
// Exact NES 2P VS Implementation ($9CAB, $9C03, $9C1B, $9552, $B283)
// =========================================================================

void DrMarioGame::start_2p_round(int lvl, SpeedSetting spd, const uint8_t shared_seq[128], const Cell (*copy_board)[BOARD_W]) {
    two_player_mode = true;
    level = lvl < 0 ? 0 : (lvl > 20 ? 20 : lvl);
    speed = spd;
    pills_dropped = 0;
    chain_combo = 0;
    combo_matches = 0;
    outgoing_garbage = 0;
    pending_garbage = 0;
    das_dir = 0;
    das_timer = 0;
    soft_drop_timer = 0;
    virus_shock_timer = 0;
    land_bounce_timer = 0;
    land_bounce_r[0] = land_bounce_r[1] = -1;
    land_bounce_c[0] = land_bounce_c[1] = -1;
    prev_rot_cw = prev_rot_ccw = prev_hard_drop = prev_pause = false;

    memcpy(capsule_seq, shared_seq, 128);
    capsule_idx = 0;

    if (copy_board != nullptr) {
        // Exact NES $9E32..$9E40: when P1.level == P2.level, P2 receives an identical virus board!
        memcpy(board, copy_board, sizeof(board));
        recount_viruses();
    } else {
        generate_viruses(level);
    }

    uint8_t pair = capsule_seq[capsule_idx++ & 127];
    next_c1 = rom_to_pill_color(NES_CAPSULE_LEFT[pair]);
    next_c2 = rom_to_pill_color(NES_CAPSULE_RIGHT[pair]);
    spawn_next_capsule();
}

void DrMarioGame::receive_garbage(int count, const PillColor colors[4]) {
    if (count < 2) return;
    int old = pending_garbage;
    int total = old + count;
    if (total > 4) total = 4;
    for (int i = 0; i < count && (old + i) < 4; ++i) {
        pending_garbage_colors[old + i] = colors[i];
    }
    pending_garbage = total;
}

void DrMario2P::start_match(int lvl1, SpeedSetting spd1, int lvl2, SpeedSetting spd2,
                            MusicTrack mus, StyleMode aud, SfxCallback sfx_cb) {
    p[0].init(10000);
    p[1].init(10000);
    p[0].level = lvl1 < 0 ? 0 : (lvl1 > 20 ? 20 : lvl1);
    p[1].level = lvl2 < 0 ? 0 : (lvl2 > 20 ? 20 : lvl2);
    p[0].speed = spd1;
    p[1].speed = spd2;
    p[0].music_track = p[1].music_track = mus;
    p[0].audio_style = p[1].audio_style = aud;
    p[0].on_sfx = sfx_cb;
    p[1].on_sfx = sfx_cb;
    crowns[0] = crowns[1] = 0;
    match_over = false;
    paused = false;
    frame_count = 0;
    start_round();
}

void DrMario2P::start_round() {
    round_winner = -1;
    paused = false;
    // Generate shared 128-capsule ring ($82B0) from P1's LFSR
    p[0].generate_capsule_sequence();
    p[0].start_2p_round(p[0].level, p[0].speed, p[0].capsule_seq, nullptr);
    // Exact NES $9CCB..$9CD9: identical board if same level, else independent virus generation!
    if (p[0].level == p[1].level) {
        p[1].start_2p_round(p[1].level, p[1].speed, p[0].capsule_seq, p[0].board);
    } else {
        p[1].rng0 = p[0].rng0;
        p[1].rng1 = p[0].rng1;
        p[1].start_2p_round(p[1].level, p[1].speed, p[0].capsule_seq, nullptr);
    }
}

void DrMario2P::update(const InputState& in1, const InputState& in2) {
    frame_count++;
    if (round_winner >= 0) return;

    // Handle pause from either player
    const bool p1_pause = in1.pressed.pause || (in1.pause && !p[0].prev_pause);
    const bool p2_pause = in2.pressed.pause || (in2.pause && !p[1].prev_pause);
    if (paused) {
        p[0].prev_pause = in1.pause;
        p[1].prev_pause = in2.pause;
        if (p1_pause || p2_pause) {
            paused = false;
            p[0].emit_sfx(SFX_MENU_START);
        }
        return;
    }
    if (p1_pause || p2_pause) {
        paused = true;
        p[0].prev_pause = in1.pause;
        p[1].prev_pause = in2.pause;
        p[0].emit_sfx(SFX_MENU_START);
        return;
    }

    InputState m1 = in1;
    m1.pause = false;
    m1.pressed.pause = false;
    InputState m2 = in2;
    m2.pause = false;
    m2.pressed.pause = false;
    p[0].update(m1);
    p[1].update(m2);

    // Exact NES sub_9C03: route outgoing combo garbage to opponent + $06F4 garbage attack SFX!
    for (int i = 0; i < 2; ++i) {
        if (p[i].outgoing_garbage >= 2) {
            p[1 - i].receive_garbage(p[i].outgoing_garbage, p[i].outgoing_garbage_colors);
            p[i].emit_sfx(SFX_GARBAGE); // Exact NES $9C13: $06F4
            p[i].outgoing_garbage = 0;
        }
    }

    // Exact NES $9552..$9595 & $B283..$B2BA: round win / draw / 3-crown match win!
    bool p0_clear = (p[0].state == STATE_STAGE_CLEAR);
    bool p1_clear = (p[1].state == STATE_STAGE_CLEAR);
    bool p0_dead  = (p[0].state == STATE_GAME_OVER);
    bool p1_dead  = (p[1].state == STATE_GAME_OVER);

    if ((p0_clear && p1_clear) || (p0_dead && p1_dead)) {
        round_winner = 2; // Draw
    } else if (p0_clear || p1_dead) {
        round_winner = 0;
        crowns[0]++;
        if (crowns[0] >= 3) match_over = true;
    } else if (p1_clear || p0_dead) {
        round_winner = 1;
        crowns[1]++;
        if (crowns[1] >= 3) match_over = true;
    }
}
