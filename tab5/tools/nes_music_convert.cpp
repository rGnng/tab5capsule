// Dr. Mario NES + SNES Seamless-Loop Music & SFX Converter Tool
// =============================================================
// Renders 100% original NES 2A03 music/SFX (from drmario_prg.bin or .nes)
// AND 100% original SNES SPC700 music (from snes/audio/spc_ram.bin)
// via libgme, automatically detects exact sample-accurate seamless loop points
// (intro + loop_start..loop_end with saved ADPCM predictor state!), and outputs:
//   - nes_music_adpcm.h  (seamless-looping NES + SNES BGM in IMA-ADPCM)
//   - nes_sfx_pcm.h      (original NES 2A03 SFX in 16-bit PCM)

#include <gme/gme.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>

static const int IMA_INDEX_TABLE[16] = { -1,-1,-1,-1,2,4,6,8, -1,-1,-1,-1,2,4,6,8 };
static const int IMA_STEP_TABLE[89] = {
     7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

struct AdpcmTrack {
    std::vector<uint8_t> data;
    uint32_t total_samples = 0;
    uint32_t loop_start    = 0;
    int16_t  loop_pred     = 0;
    int8_t   loop_step     = 0;
    bool     loops         = true;
};

static AdpcmTrack encode_ima_adpcm(const std::vector<int16_t>& pcm, uint32_t loop_start, bool loops) {
    AdpcmTrack tr;
    tr.total_samples = (uint32_t)pcm.size();
    tr.loop_start = loop_start;
    tr.loops = loops;
    tr.data.reserve((pcm.size() + 1) / 2);

    int predictor = 0, step_idx = 0;
    uint8_t cur = 0; bool hi = false;
    for (size_t i = 0; i < pcm.size(); ++i) {
        if (i == loop_start) {
            tr.loop_pred = (int16_t)predictor;
            tr.loop_step = (int8_t)step_idx;
        }
        int step = IMA_STEP_TABLE[step_idx];
        int diff = pcm[i] - predictor;
        int nib = 0;
        if (diff < 0) { nib = 8; diff = -diff; }
        int vp = step >> 3;
        if (diff >= step)      { nib |= 4; diff -= step;      vp += step; }
        if (diff >= (step>>1)) { nib |= 2; diff -= (step>>1); vp += (step>>1); }
        if (diff >= (step>>2)) { nib |= 1;                    vp += (step>>2); }
        predictor += (nib & 8) ? -vp : vp;
        if (predictor > 32767) predictor = 32767;
        if (predictor < -32768) predictor = -32768;
        step_idx += IMA_INDEX_TABLE[nib];
        if (step_idx < 0) step_idx = 0;
        if (step_idx > 88) step_idx = 88;
        if (!hi) { cur = (uint8_t)(nib & 0x0F); hi = true; }
        else     { cur |= (uint8_t)((nib & 0x0F) << 4); tr.data.push_back(cur); hi = false; }
    }
    if (hi) tr.data.push_back(cur);
    return tr;
}

// Automatically find the exact seamless loop (loop_start, loop_end) in a rendered PCM recording!
// Searches candidate loop periods between min_sec and max_sec using coarse-to-fine L1 matching
// on a 0.5-second window starting at anchor = intro_sec.
// Automatically find the exact seamless full-song loop (loop_start, loop_end) in a rendered PCM recording!
// Stage 1: Coarse search on 100 Hz amplitude envelope (10ms bins) over a 6-second window —
//          immune to square-wave/noise phase & prevents false half-song cuts!
// Stage 2: Fine sample-accurate L1 search (+-512 samples) for seamless waveform phase alignment.
static void find_seamless_loop(const std::vector<int16_t>& pcm, int sr,
                               int intro_sec, int min_period_sec, int max_period_sec,
                               uint32_t& out_loop_start, uint32_t& out_loop_end) {
    const int bin = sr / 100; // 10ms envelope bin (~220 samples)
    const int n_bins = (int)pcm.size() / bin;
    std::vector<float> env(n_bins, 0.0f);
    for (int b = 0; b < n_bins; ++b) {
        double s = 0;
        const int base = b * bin;
        for (int k = 0; k < bin; ++k) s += abs((int)pcm[base + k]);
        env[b] = (float)(s / bin);
    }

    int anchor_b = intro_sec * 100;
    int win_b = 600; // 6.0 sec comparison window!
    if (win_b > min_period_sec * 50) win_b = min_period_sec * 50;
    int min_pb = min_period_sec * 100;
    int max_pb = max_period_sec * 100;
    if (anchor_b + max_pb + win_b >= n_bins) max_pb = n_bins - anchor_b - win_b - 1;

    int best_pb = min_pb;
    double best_e = 1e30;
    for (int pb = min_pb; pb <= max_pb; ++pb) {
        double err = 0;
        for (int k = 0; k < win_b; ++k) {
            err += fabs((double)env[anchor_b + k] - (double)env[anchor_b + pb + k]);
        }
        if (err < best_e) { best_e = err; best_pb = pb; }
    }

    // Stage 2: Fine sample-accurate waveform L1 search around best_pb * bin (+-512 samples)
    int anchor = (anchor_b * bin) & ~1;
    int center_p = best_pb * bin;
    int fine_win = sr / 2;
    int lo = center_p - 512; if (lo < min_period_sec * sr) lo = min_period_sec * sr;
    int hi = center_p + 512; if (anchor + hi + fine_win >= (int)pcm.size()) hi = (int)pcm.size() - anchor - fine_win - 1;

    int fine_best = center_p;
    double fine_err = 1e30;
    for (int p = lo; p <= hi; p += 2) {
        double err = 0;
        for (int k = 0; k < fine_win; k += 2) {
            err += abs((int)pcm[anchor + k] - (int)pcm[anchor + p + k]);
        }
        if (err < fine_err) { fine_err = err; fine_best = p; }
    }

    out_loop_start = (uint32_t)(anchor & ~1);
    out_loop_end   = (uint32_t)((anchor + fine_best) & ~1);
    printf("   loop detected: start=%.2fs end=%.2fs (period=%.3fs, env_err=%.1f, wav_err=%.1f)\n",
           out_loop_start / (double)sr, out_loop_end / (double)sr,
           (out_loop_end - out_loop_start) / (double)sr,
           best_e / win_b, fine_err / (fine_win / 2.0));
}

static std::vector<uint8_t> make_nes_nsf(const uint8_t* prg32k, uint16_t reg, uint8_t id) {
    std::vector<uint8_t> nsf(128 + 0x8000, 0);
    memcpy(&nsf[0], "NESM\x1A", 5);
    nsf[5]=1; nsf[6]=1; nsf[7]=1;
    nsf[8]=0x00; nsf[9]=0x80;
    nsf[10]=0x80; nsf[11]=0xFF;
    nsf[12]=0x70; nsf[13]=0xD4;
    nsf[110]=0x1A; nsf[111]=0x41;
    memcpy(&nsf[128], prg32k, 0x8000);
    uint8_t* p = &nsf[128 + 0x7F80];
    p[0]=0x20; p[1]=0xBF; p[2]=0xD2;
    p[3]=0xA9; p[4]=id;
    p[5]=0x8D; p[6]=reg & 0xFF; p[7]=reg >> 8;
    p[8]=0x60;
    return nsf;
}

static std::vector<uint8_t> make_snes_spc(const uint8_t* ram64k, uint8_t song_id) {
    std::vector<uint8_t> spc(0x10200, 0);
    memcpy(&spc[0], "SNES-SPC700 Sound File Data v0.30", 33);
    spc[0x21]=26; spc[0x22]=26; spc[0x23]=27; spc[0x24]=30;
    spc[0x25]=0x00; spc[0x26]=0x08; spc[0x2B]=0xEF;
    memcpy(&spc[0x100], ram64k, 65536);
    uint8_t* p = &spc[0x100 + 0x08F5];
    p[0]=0xE8; p[1]=0x00; p[2]=0xC8; p[3]=0x00; p[4]=0xD0; p[5]=0x02;
    p[6]=0xE8; p[7]=song_id; p[8]=0xD4; p[9]=0x00; p[10]=0x6F;
    spc[0x10100+0x0C]=0x7F; spc[0x10100+0x1C]=0x7F; spc[0x10100+0x5D]=0x3C;
    return spc;
}

static std::vector<int16_t> render_gme_mono(const std::vector<uint8_t>& img, int secs, int sr) {
    Music_Emu* emu = nullptr;
    if (const char* err = gme_open_data(img.data(), img.size(), &emu, sr)) {
        fprintf(stderr, "gme error: %s\n", err);
        return {};
    }
    gme_start_track(emu, 0);
    int n = secs * sr;
    std::vector<int16_t> st(n * 2);
    gme_play(emu, n * 2, st.data());
    gme_delete(emu);
    std::vector<int16_t> mono(n);
    for (int i = 0; i < n; ++i) mono[i] = (int16_t)(((int32_t)st[i*2] + (int32_t)st[i*2+1]) / 2);
    return mono;
}

static void emit_adpcm(FILE* out, const char* name, const AdpcmTrack& tr) {
    fprintf(out, "static const uint8_t %s_DATA[%zu] = {\n", name, tr.data.size());
    for (size_t i = 0; i < tr.data.size(); ++i) {
        if (i % 16 == 0) fprintf(out, "    ");
        fprintf(out, "0x%02X,", tr.data[i]);
        if (i % 16 == 15 || i + 1 == tr.data.size()) fprintf(out, "\n");
    }
    fprintf(out, "};\n");
    fprintf(out, "static constexpr AdpcmTrackInfo %s = { %s_DATA, %u, %u, %d, %d, %s };\n\n",
            name, name, tr.total_samples, tr.loop_start, (int)tr.loop_pred, (int)tr.loop_step,
            tr.loops ? "true" : "false");
}

int main(int argc, char** argv) {
    std::string prg_path, spc_path, out_dir = ".";
    int sr = 22050;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if ((a == "--prg" || a == "--rom") && i + 1 < argc) prg_path = argv[++i];
        else if (a == "--spc" && i + 1 < argc) spc_path = argv[++i];
        else if (a == "--out-dir" && i + 1 < argc) out_dir = argv[++i];
        else if (a == "--rate" && i + 1 < argc) sr = atoi(argv[++i]);
    }
    if (prg_path.empty()) {
        fprintf(stderr, "Usage: %s --prg <drmario_prg.bin|drmario.nes> [--spc <spc_ram.bin>] --out-dir <dir>\n", argv[0]);
        return 1;
    }

    FILE* f = fopen(prg_path.c_str(), "rb");
    fseek(f, 0, SEEK_END); long fsz = ftell(f); fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> raw(fsz); fread(raw.data(), 1, fsz, f); fclose(f);
    const uint8_t* prg = (fsz >= 16 + 0x8000 && memcmp(raw.data(), "NES\x1A", 4) == 0) ? raw.data() + 16 : raw.data();

    std::vector<uint8_t> spc_ram;
    if (!spc_path.empty()) {
        FILE* sf = fopen(spc_path.c_str(), "rb");
        if (sf) { spc_ram.resize(65536); fread(spc_ram.data(), 1, 65536, sf); fclose(sf); }
    }

    FILE* bout = fopen((out_dir + "/nes_music_adpcm.h").c_str(), "w");
    fprintf(bout, "#pragma once\n#include <stdint.h>\n#include <stdbool.h>\n\n");
    fprintf(bout, "static constexpr int NES_ADPCM_RATE = %d;\n", sr);
    fprintf(bout, "struct AdpcmTrackInfo {\n");
    fprintf(bout, "    const uint8_t* data;\n    uint32_t total_samples;\n    uint32_t loop_start;\n    int16_t loop_pred;\n    int8_t loop_step;\n    bool loops;\n};\n\n");

    size_t total_kb = 0;

    // Exact verified NES $06F5 IDs (all loop continuously in original ROM!):
    //   6  = Title Screen ($984F)
    //   7  = Select / Options Screen ($99ED)
    //   4  = Fever ($A27E[0])
    //   2  = Chill ($A27E[1])
    //   9  = Fever Stage Clear ($A27B[0]) — loops continuously!
    //   10 = Chill Stage Clear ($A27B[1]) — loops continuously!
    //   5  = Game Over ($95C8) — loops continuously!
    struct LoopSpec { const char* name; uint8_t id; bool loops; int cap_s; int intro_s; int min_p; int max_p; };
    const LoopSpec nes_list[] = {
        { "NES_BGM_TITLE",       6,  true, 110, 16, 15, 75 },
        { "NES_BGM_SELECT",      7,  true,  55,  4,  8, 35 },
        { "NES_BGM_FEVER",       4,  true, 140, 12, 30, 80 },
        { "NES_BGM_CHILL",       2,  true, 140, 12, 56, 66 },
        { "NES_BGM_CLEAR_FEVER", 9,  true,  40,  6,  6, 24 },
        { "NES_BGM_CLEAR_CHILL", 10, true,  40,  6,  6, 24 },
        { "NES_BGM_GAME_OVER",   5,  true,  45, 10,  4, 24 },
        { "NES_BGM_VS_WIN",      11, true,  35,  4,  4, 16 },
        { "NES_BGM_INTERMISSION",8,  false, 12,  0,  4, 10 },
        { "NES_BGM_ENDING",      12, true,  55,  6, 10, 35 },
    };

    for (const auto& t : nes_list) {
        printf("Rendering %s (NES $06F5=%d)...\n", t.name, t.id);
        auto pcm = render_gme_mono(make_nes_nsf(prg, 0x06F5, t.id), t.cap_s, sr);
        uint32_t ls = 0, le = (uint32_t)pcm.size();
        if (t.loops) {
            find_seamless_loop(pcm, sr, t.intro_s, t.min_p, t.max_p, ls, le);
            pcm.resize(le);
        }
        auto tr = encode_ima_adpcm(pcm, ls, t.loops);
        total_kb += tr.data.size();
        printf("  -> %.1f KB\n", tr.data.size() / 1024.0);
        emit_adpcm(bout, t.name, tr);
    }

    if (!spc_ram.empty()) {
        // Exact verified SNES Dr. Mario SPC song IDs from snes/Dr._Mario/listing.asm ($81:982F + $80:A24C):
        //   3  ($D04C) = Title / Options (loops!)
        //   2  ($D03C) = Fever (loops!)
        //   1  ($D09C) = Chill (loops!)
        //   7  ($D06C) = Stage Clear / Results (loops!)
        //   11 ($D08C) = Game Over jingle (5s one-shot)
        const LoopSpec snes_list[] = {
            { "SNES_BGM_TITLE",       3, true, 100,  8, 15, 70 },
            { "SNES_BGM_FEVER",       2, true, 160, 12, 35, 95 },
            { "SNES_BGM_CHILL",       1, true, 120, 10, 20, 80 },
            { "SNES_BGM_STAGE_CLEAR", 7, true,  50,  4,  8, 35 },
            { "SNES_BGM_GAME_OVER",  11, false,  6,  0,  0,  0 },
        };
        for (const auto& t : snes_list) {
            printf("Rendering %s (SNES id=%d)...\n", t.name, t.id);
            auto pcm = render_gme_mono(make_snes_spc(spc_ram.data(), t.id), t.cap_s, sr);
            uint32_t ls = 0, le = (uint32_t)pcm.size();
            if (t.loops) {
                find_seamless_loop(pcm, sr, t.intro_s, t.min_p, t.max_p, ls, le);
                pcm.resize(le);
            }
            auto tr = encode_ima_adpcm(pcm, ls, t.loops);
            total_kb += tr.data.size();
            printf("  -> %.1f KB\n", tr.data.size() / 1024.0);
            emit_adpcm(bout, t.name, tr);
        }
    } else {
        // NES-only build fallback aliases so firmware & tests compile cleanly without --spc
        fprintf(bout, "static constexpr AdpcmTrackInfo SNES_BGM_TITLE       = NES_BGM_TITLE;\n");
        fprintf(bout, "static constexpr AdpcmTrackInfo SNES_BGM_FEVER       = NES_BGM_FEVER;\n");
        fprintf(bout, "static constexpr AdpcmTrackInfo SNES_BGM_CHILL       = NES_BGM_CHILL;\n");
        fprintf(bout, "static constexpr AdpcmTrackInfo SNES_BGM_STAGE_CLEAR = NES_BGM_CLEAR_FEVER;\n");
        fprintf(bout, "static constexpr AdpcmTrackInfo SNES_BGM_GAME_OVER   = NES_BGM_GAME_OVER;\n\n");
    }
    fclose(bout);
    printf("Total BGM ADPCM: %.1f KB\n", total_kb / 1024.0);

    // Render all 8 original NES 2A03 SFX into nes_sfx_pcm.h (22050 Hz 16-bit mono PCM)
    struct SfxSpec { const char* name; uint16_t reg; uint8_t id; };
    const SfxSpec sfx_list[] = {
        { "NES_SFX_MOVE",        0x06F1, 3 },
        { "NES_SFX_ROTATE",      0x06F1, 5 },
        { "NES_SFX_LAND",        0x06F1, 7 },
        { "NES_SFX_CLEAR",         0x06F1, 2 },
        { "NES_SFX_VIRUS_CLEAR",   0x06F1, 4 },
        { "NES_SFX_VIRUS_EXTINCT", 0x06F1, 9 },
        { "NES_SFX_SPEED_UP",      0x06F1, 6 },
        { "NES_SFX_GARBAGE",       0x06F4, 1 },
        { "NES_SFX_FALL",          0x06F3, 2 },
        { "NES_SFX_MENU_TICK",   0x06F1, 3 },
        { "NES_SFX_MENU_START",  0x06F1, 1 },
    };
    FILE* sout = fopen((out_dir + "/nes_sfx_pcm.h").c_str(), "w");
    fprintf(sout, "#pragma once\n#include <stdint.h>\n\n");
    fprintf(sout, "// Generated by nes_music_convert -- Original NES 2A03 SFX (%d Hz 16-bit mono)\n\n", sr);
    size_t sfx_bytes = 0;
    for (const auto& s : sfx_list) {
        auto pcm = render_gme_mono(make_nes_nsf(prg, s.reg, s.id), 1, sr);
        int end = (int)pcm.size() - 1;
        while (end > 256 && abs((int)pcm[end]) < 45) end--;
        end = std::min((int)pcm.size(), end + 64);
        fprintf(sout, "static const int16_t %s[%d] = {\n", s.name, end);
        for (int i = 0; i < end; ++i) {
            if (i % 12 == 0) fprintf(sout, "    ");
            fprintf(sout, "%6d,", (int)pcm[i]);
            if (i % 12 == 11 || i + 1 == end) fprintf(sout, "\n");
        }
        fprintf(sout, "};\n");
        fprintf(sout, "static constexpr int %s_LEN = %d;\n\n", s.name, end);
        sfx_bytes += (size_t)end * 2;
    }
    fclose(sout);
    printf("Total SFX PCM: %.1f KB -> %s/nes_sfx_pcm.h\n", sfx_bytes / 1024.0, out_dir.c_str());
    return 0;
}
