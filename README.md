# Tab5Capsule

A clean-room, cycle-accurate recreation of classic capsule-matching puzzle gameplay for the **M5Stack Tab5** (ESP32-P4, 1280×720 MIPI-DSI, ES8388 audio, USB-A Host) with a native macOS SDL2 preview and standalone ROM asset extraction & audio conversion tools.

## Features

- **Bit-Exact 6502 Gameplay Engine (1P & 2P VS)**
  - Authentic 16-bit LFSR RNG, 128-capsule ring buffer, exact virus generator with level height caps and distance-2 neighbor conflict avoidance, 55-entry gravity speed table, 16f/6f DAS with wall charge, left wall-kick & left-hold rotation shift, exact 22-step capsule throw arc, and 16px big-virus bounce animation.
  - Full **2P VS** mode with shared 128-capsule ring, mirrored same-level virus boards, 2/3/4-match combo garbage attacks, and 3-crown match rules.
  - Modern quality-of-life additions: **Ghost piece projection** and **Hard Drop** with authentic NES 2C02 OAM `Y+1` landing pop.
- **Locked 60 FPS Direct MIPI-DSI Rendering (1280×720)**
  - Composes in a native `320×240` SRAM framebuffer (256×240 center stage + seamless 4-tile ROM-textured checkerboard wings) and expands `4×3` directly into the `720×1280` hardware DPI framebuffer with dirty-column skipping.
- **Seamless-Looping NES 2A03 & SNES SPC700 Audio**
  - Envelope + waveform loop detector produces sample-accurate seamless IMA-ADPCM loops for all NES and optional SNES tracks, plus authentic 2A03 PCM SFX.
  - Switchable **NES / SNES** sound source on Options Page 2 (persisted in NVS).
  - Anti-pop continuous audio streaming with 3.5 mm headphone jack auto-switching and tuned ES8388 headphone output gain.
- **Full M5Stack Tab5 Hardware Integration**
  - **USB Host Gamepad & Keyboard** support (with USB-A 5V VBUS power and hub support, adapted from `rGnng/tab5tris`).
  - **Tab5 System Options** (press `SELECT` or tap the top-right corner on the Title Screen): Volume, Brightness, Screen Rotation (0° / 180° default), 500 mA Battery Charging, Audio Output (Auto / Speaker / Headphone), and live USB device status — all persisted in NVS.

---

## Screenshots

| Title Screen | Tab5 System Options |
| :---: | :---: |
| ![Title Screen](docs/screenshots/01_title.png) | ![Tab5 System Options](docs/screenshots/02_tab5_options.png) |

| Options Screen (Page 1) | Options Screen (Page 2 — Sound Source) |
| :---: | :---: |
| ![Options Page 1](docs/screenshots/03_options_page1.png) | ![Options Page 2](docs/screenshots/04_options_page2.png) |

| 1P Gameplay | Stage 1 Clear |
| :---: | :---: |
| ![1P Gameplay](docs/screenshots/05_gameplay.png) | ![Stage 1 Clear](docs/screenshots/06_stage_clear.png) |

> *Dr. Mario and Nintendo® are intellectual property and registered trademarks of Nintendo Co., Ltd.*

---

## Building from Your Own ROM

This repository contains **source code and extraction tools only** — no copyrighted ROM images, graphics, or audio assets are included. You must supply your own lawfully obtained 64 KB iNES ROM dump (`drmario.nes`) — and optionally an SNES SPC RAM dump (`spc_ram.bin`) for switchable SNES music — to generate the local asset headers before compiling.

### Prerequisites

- **ESP-IDF v5.5.6** (configured for `esp32p4`)
- **Python 3** with `Pillow` (`pip install pillow`)
- **C++17 compiler** (`clang++` or `g++`) and **`libgme`** (`brew install game-music-emu` on macOS, or `apt install libgme-dev` on Linux)
- **SDL2** (optional, for the native macOS/Linux desktop preview: `brew install sdl2`)
- **M5Unified & M5GFX** placed in `tab5/components/M5Unified` and `tab5/components/M5GFX` (or added via ESP Component Manager)

### Step 1 — Extract NES Graphics, Nametables, Palettes & NSF

Run `nes_rom_extract.py` against your lawfully obtained 64 KB iNES ROM dump:

```bash
python3 tab5/tools/nes_rom_extract.py \
  --rom /path/to/your_drmario.nes \
  --out-dir tab5/main
```

This generates the following **local-only** files (excluded from git by `.gitignore`):
- `tab5/main/nes_rom_assets.h` — Master palette, screen palettes, CHR banks 0/2/3/5, Title / Options (1P & 2P) / 1P / 2P nametables, and OAM metasprites
- `tab5/main/nes_logo_data.h` — Extracted title logo bitmap
- `tab5/main/drmario_prg.bin` — 32 KB PRG ROM image for the audio converter
- `tab5/main/drmario.nsf` — Standalone 16-track NSF image

### Step 2 — Convert Seamless-Looping Music & SFX

Compile and run `nes_music_convert.cpp` using `libgme` to render and IMA-ADPCM-encode all looping BGM tracks (and optionally SNES SPC700 music if you pass `--spc`):

```bash
clang++ -O2 -std=c++17 $(pkg-config --cflags --libs libgme) \
  tab5/tools/nes_music_convert.cpp \
  -o tab5/tools/nes_music_convert

# NES music only:
./tab5/tools/nes_music_convert \
  --prg tab5/main/drmario_prg.bin \
  --out-dir tab5/main

# NES + SNES switchable music (optional):
./tab5/tools/nes_music_convert \
  --prg tab5/main/drmario_prg.bin \
  --spc /path/to/your_snes_spc_ram.bin \
  --out-dir tab5/main
```

This generates both `tab5/main/nes_music_adpcm.h` (BGM) and `tab5/main/nes_sfx_pcm.h` (all 8 NES 2A03 SFX) locally in `tab5/main/`. When `--spc` is omitted, SNES track symbols alias cleanly to the NES tracks so firmware builds without an SNES dump.

### Step 3 — Run the Automated E2E Test Suite (Optional)

Verify the game engine, RNG, virus generation, rotation/DAS, 2P garbage rules, PPU rendering, and ADPCM loop metadata on your host machine:

```bash
clang++ -O2 -std=c++17 -Itab5/main \
  tab5/tests/e2e_test.cpp \
  tab5/main/drmario_game.cpp \
  tab5/main/nes_ppu_render.cpp \
  -o tab5/tests/e2e_test

./tab5/tests/e2e_test
```

### Step 4 — Build & Flash M5Stack Tab5 Firmware

```bash
source ~/esp/esp-idf-5.5.6/export.sh
cd tab5
idf.py set-target esp32p4
idf.py build
idf.py -p /dev/cu.usbmodem1101 flash
```

> **Note on Dependencies & ESP32-P4 Chip Revision:** `M5Unified`, `M5GFX`, `espressif/usb`, and `espressif/usb_host_hid` are fetched automatically by ESP-IDF Component Manager via `tab5/main/idf_component.yml`. `tab5/sdkconfig.defaults` sets `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y` and `CONFIG_ESP32P4_REV_MIN_1=y` for Tab5 rev v1.3 boards, and `tab5/partitions.csv` allocates an 8 MB `factory` app partition out of the 16 MB flash.

### Optional — Build & Run Desktop SDL2 Preview

```bash
clang++ -O2 -std=c++17 -Itab5/main $(sdl2-config --cflags) \
  mac_preview/preview_main.cpp \
  tab5/main/drmario_game.cpp \
  tab5/main/nes_ppu_render.cpp \
  $(sdl2-config --libs) \
  -o mac_preview/drmario_preview

./mac_preview/drmario_preview
```

---

## Controls

### M5Stack Tab5
- **Title Screen:** Tap `1 PLAYER GAME` / `2 PLAYER GAME`, or press `SELECT` on a USB controller (or tap the top-right corner) to open **Tab5 Options**.
- **Options Screen:** Tap or use D-Pad to adjust Level, Speed, and Music; press `Down` or tap the blinking `▼` arrow to flip to **Page 2** (`SOUND SOURCE: NES / SNES`).
- **1P Gameplay (Touch):** Left side = D-Pad (top = Hard Drop, bottom = Soft Drop, left/right = Move); Right side = Rotate CCW / CW; Top-right = Pause.
- **2P Gameplay (Touch / USB):** Split-screen multi-touch (left half = P1, right half = P2), or USB Gamepad (P1) + USB Keyboard / Touch (P2).

### Desktop Preview
- **1P:** Arrow keys / `WASD` to move & soft drop, `Z` / `X` to rotate, `Space` / `Up` for hard drop, `P` to pause, `Enter` to confirm, `Esc` to return.
- **2P:** P1 = `A/D/S` + `Q/E` rotate + `W`/`LShift`/`F` hard drop; P2 = `Arrows` + `Z/X` rotate + `Up`/`Space`/`RShift` hard drop.

---

## Legal & Personal Use Notice

### ROM requirements and personal use

**Tab5Capsule** publishes independently written game code and open-source build and extraction tools. To build for **M5Stack Tab5**, supply your own lawfully obtained ROM dump of the supported NES game version (and optional SNES audio dump). The tools extract the required game data on your machine before compiling the firmware.

The firmware is for your personal use only. Keep your ROM dump, extracted assets, and generated firmware private. Do not upload or redistribute them, including through forks, release downloads, or public CI artifacts.

The open-source licenses in this repository apply to the files they cover. Rights in the original game's code, artwork, music, and branding remain with their respective holders. Build and use the firmware only where applicable law permits it or you have permission from the relevant rights holders. In the United States, fair use is assessed case by case. In Japan, Articles 30(1) and 47-6(1) may permit copying and adaptation for private use when their conditions are met.

### Reference: NES Game Recreation Legality Guidance

#### Source-only release

The public repository for a game project following this workflow contains independently written game code and open-source build and extraction tools. Keep original ROMs, extracted game assets, and firmware containing those assets out of the repository, release downloads, and public CI artifacts.

1. Each user supplies their own lawfully obtained ROM dump of a supported game version.
2. The user runs the extractor on their own machine before compiling the firmware for the target device.
3. The user keeps the ROM dump, extracted assets, and generated firmware private. The generated firmware is for personal use only and may not be redistributed.

The licenses for the project's source and tools apply to the files they cover. Rights in the original game's code, artwork, music, and branding remain with their respective holders.

#### United States

**Source release.** Publishing independently written code and an extractor that embeds no original game material does not itself distribute the original game's files. Gameplay methods and rules are generally outside copyright protection. Copyright can protect a game's particular code, artwork, music, and other creative expression. [17 U.S.C. § 106](https://www.govinfo.gov/content/pkg/USCODE-2024-title17/html/USCODE-2024-title17-chap1-sec106.htm) · [U.S. Copyright Office guidance on games](https://www.copyright.gov/register/tx-games.html)

**Local build.** Extracting original assets and embedding them in firmware makes new copies. Private, noncommercial use can favor fair use. The analysis also considers the nature of the work, how much is copied, and the effect on the potential market. Owning the cartridge and keeping the image private do not by themselves establish fair use. [17 U.S.C. § 107](https://www.govinfo.gov/content/pkg/USCODE-2024-title17/html/USCODE-2024-title17-chap1-sec107.htm) · [U.S. Copyright Office fair-use guidance](https://www.copyright.gov/fair-use/more-info.html)

#### Japan

**Local build.** Article 30(1) of Japan's Copyright Act permits users to make their own copies for private use, subject to statutory exclusions. Article 47-6(1) extends that exception to qualifying adaptations. These provisions can support a local, personal build from a lawfully obtained dump. The exclusions include knowingly making a copy enabled by circumventing technological protection measures and certain downloads known to infringe copyright. [Japan Agency for Cultural Affairs guidance](https://www.bunka.go.jp/seisaku/chosakuken/kaizoku/assets/pdf/93952901_01.pdf#page=20) · [Article 30 guidance](https://www.bunka.go.jp/seisaku/chosakuken/seidokaisetsu/seminar/2025/pdf/94270801_01.pdf#page=35)

**Distribution and integrity.** The private-use exception does not cover publicly uploading the generated firmware. Authors' moral rights, including the right to preserve a work's integrity, remain a separate consideration under Articles 20 and 50. The Supreme Court's *Tokimeki Memorial* decision involved a tool that altered the game's story. None of the authorities cited here decides the exact workflow of building NES-derived firmware for a different device. [Japanese Copyright Act](https://laws.e-gov.go.jp/law/345AC0000000048) · [*Tokimeki Memorial* decision](https://www.courts.go.jp/app/files/hanrei_jp/268/052268_hanrei.pdf)
