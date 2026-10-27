# ESP32-S3 Navidrome Music Player — User Manual

**Firmware:** `1.0.1` (`FIRMWARE_VERSION`, set in `platformio.ini`)
**Source:** `src/main.cpp` (single-file firmware)
**Target:** ESP32-S3 (16 MB flash, 8 MB OPI PSRAM), Arduino framework via PlatformIO

---

## Table of contents

1. [Overview](#1-overview)
2. [Features at a glance](#2-features-at-a-glance)
3. [Requirements](#3-requirements)
4. [Hardware and wiring](#4-hardware-and-wiring)
5. [Configuration](#5-configuration)
6. [Building and flashing](#6-building-and-flashing)
7. [First boot and start-up sequence](#7-first-boot-and-start-up-sequence)
8. [Using the touch display](#8-using-the-touch-display)
   - [8.1 Screen layout and navigation bar](#81-screen-layout-and-navigation-bar)
   - [8.2 Home](#82-home)
   - [8.3 Library screens (Artists, Albums, Songs, Playlists, Radio, Recent)](#83-library-screens)
   - [8.4 Now Playing](#84-now-playing)
   - [8.5 SD Card page](#85-sd-card-page)
   - [8.6 Mixer page](#86-mixer-page)
   - [8.7 Bass page (EQ + effects)](#87-bass-page-eq--effects)
9. [Web interface and HTTP API](#9-web-interface-and-http-api)
10. [Recording (MP3)](#10-recording-mp3)
11. [Over-the-air firmware updates](#11-over-the-air-firmware-updates)
12. [Signal flow and architecture](#12-signal-flow-and-architecture)
13. [Function reference](#13-function-reference)
14. [Data structures and constants](#14-data-structures-and-constants)
15. [Serial diagnostics reference](#15-serial-diagnostics-reference)
16. [Troubleshooting](#16-troubleshooting)
17. [Customising the firmware](#17-customising-the-firmware)
18. [Limitations and known constraints](#18-limitations-and-known-constraints)

---

## 1. Overview

This firmware turns an ESP32-S3 into a self-contained, touch-operated music
player for a [Navidrome](https://www.navidrome.org/) (Subsonic-compatible)
server. It streams MP3 at up to 320 kbit/s over Wi-Fi to an I2S DAC
(PCM5101), browses the library through the Subsonic REST API, and shows a
320×240 colour UI on an ILI9341 TFT with an XPT2046 touch controller.

Three audio sources are supported:

| Source | Transport | Where it goes |
|---|---|---|
| Navidrome library (artists → albums → songs) | HTTP stream, `format=mp3` | PCM5101 output |
| Internet radio stations defined in Navidrome | HTTP ICY stream | PCM5101 output |
| Audio files on the SD card | Local file | PCM5101 output |

In addition the device has a **bass input** — a PCM1808 ADC fed from an
instrument — which is captured, equalised and processed with effects, then
**mixed into the output alongside the music**. The mix is controlled from the
Mixer page (faders + VU meters) and the Bass page (5-band EQ, five effects with
presets).

Everything audible at the output can be **recorded to MP3** on the SD card at
the push of a button, and the recordings can be downloaded from the built-in
web page.

---

## 2. Features at a glance

- **Touch UI** — 11 screens, swipe-scrolling lists, drag faders, marquee text,
  on-screen dialogs.
- **Navidrome browser** — Artists → Albums → Songs, Playlists, Recently Added,
  Internet Radio.
- **Playback controls** — play/pause, previous, next, shuffle, seek/scrub,
  volume up/down.
- **Scrobbling** — reports "now playing" and completed plays back to Navidrome.
- **Radio metadata** — parses ICY `StreamTitle` ("Artist - Title"), station
  name and bitrate; shows a live stereo VU meter.
- **SD playback** — scans the root folder for MP3/WAV/AAC/M4A/FLAC/OGG and
  plays them directly; delete files from the device.
- **Recording** — 128 kbit/s stereo MP3 to `/RECORD_0001.mp3` … `/RECORD_9999.mp3`,
  numbered automatically, written to SD through a PSRAM ring buffer.
- **Mixer** — separate music, bass-in and master-output levels with VU meters.
- **Bass processing** — 5-band graphical EQ (60 Hz, 250 Hz, 1 kHz, 4 kHz,
  10 kHz, ±12 dB), an EQ bypass, and five switchable effects (DRIVE, FUZZ,
  CHORUS, DELAY, REVERB), each with three controls and four named presets.
- **Web page** — remote control and status from any phone or browser, plus a
  download list for recordings and a live 5-band EQ / effect editor.
- **OTA updates** — ArduinoOTA/espota upload, no USB cable needed after the
  first flash.
- **Persistent-free design** — settings live in RAM; a reboot restores the
  compiled-in defaults (see [§18](#18-limitations-and-known-constraints)).

---

## 3. Requirements

### Hardware

| Item | Notes |
|---|---|
| ESP32-S3 module | 16 MB flash, **OPI PSRAM** (e.g. N16R8 dev board / 4D Systems Gen4-ESP32-24 as used here) |
| ILI9341 TFT, 320×240, SPI | With backlight pin |
| XPT2046 touch controller | Shares the SPI bus with the display |
| microSD card | FAT32; SPI interface; used for recordings and local playback |
| PCM5101 I2S DAC | Stereo output to your amplifier |
| PCM1808 I2S ADC | Bass/instrument input (optional; the device runs without it) |

PSRAM is **required**: the recorder ring, playlist response buffer, encoder
output buffer and all effect delay lines live there.

### Software

- [PlatformIO](https://platformio.org/) (CLI or the VS Code extension).
  All libraries are pinned in `platformio.ini` and downloaded automatically:
  Adafruit GFX / ILI9341, XPT2046_Touchscreen, ArduinoJson,
  ESP32-audioI2S 3.0.12, arduino-audio-tools v1.2.6, codec-shine.
- A Navidrome server reachable on the local network with a Subsonic user
  account and API version 1.16.1.

---

## 4. Hardware and wiring

All pin numbers are defined at the top of `src/main.cpp`. Change them there if
your board differs.

### Display and touch (shared SPI bus)

The bus is brought up as `SPI.begin(T_CLK, T_DO, T_DIN)` — i.e. SCK = 12,
MISO = 13, MOSI = 11.

| Signal | GPIO | Macro |
|---|---:|---|
| TFT chip select | 10 | `TFT_CS` |
| TFT data/command | 9 | `TFT_DC` |
| TFT reset | 8 | `TFT_RST` |
| TFT backlight | 7 | `TFT_BL` (driven HIGH in `setup()`) |
| Touch SPI clock | 12 | `T_CLK` |
| Touch SPI MOSI | 11 | `T_DIN` |
| Touch SPI MISO | 13 | `T_DO` |
| Touch chip select | 6 | `T_CS` |
| Touch IRQ | 4 | `T_IRQ` |

### SD card (same SPI bus)

| Signal | GPIO | Macro |
|---|---:|---|
| SD chip select | 5 | `SD_CS` |
| SPI clock | — | `SD_SPI_SPEED` = 20 MHz |

> The card is initialised with `SD.begin(SD_CS, SPI, 20000000)`. If your card
> is marginal, lower `SD_SPI_SPEED` to `10000000`.

### PCM5101 DAC — playback output (I2S port 0)

| Signal | GPIO | Macro |
|---|---:|---|
| BCK / bit clock | 16 | `I2S_BCLK` |
| LRC / word select | 15 | `I2S_LRC` |
| DIN / data | 17 | `I2S_DOUT` |
| SCK / system clock | 14 | `I2S_SCK` (defined for reference; the ESP32-audioI2S library drives the DAC) |

### PCM1808 ADC — bass input (I2S port 1)

| Signal | GPIO | Macro |
|---|---:|---|
| SCK / MCLK | 21 | `BASS_I2S_SCK` |
| BCK / bit clock | 1 | `BASS_I2S_BCLK` |
| LRC / word select | 2 | `BASS_I2S_LRC` |
| DOUT / data in | 18 | `BASS_I2S_DIN` |

The bass input runs independently on `I2S_NUM_1` at 44.1 kHz, 32-bit
frames (24-bit data), and is allowed to be absent — `initBassInput()` reports
failure and the rest of the player keeps working.

---

## 5. Configuration

All settings are compile-time constants near the top of `src/main.cpp`.

| Setting | Variable | Default | Meaning |
|---|---|---|---|
| Wi-Fi SSID | `WIFI_SSID` | `WIFI_SSID`| Network name; `connectWiFi()` waits up to 20 s |
| Wi-Fi password | `WIFI_PASSWORD` | — | — |
| Navidrome host | `NAVIDROME_HOST` | `Host_IP` | IP or hostname of the server |
| Navidrome port | `NAVIDROME_PORT` | `4533` | Subsonic HTTP port |
| Subsonic user | `NAVIDROME_USER` | `Username` | Credentials used in every API URL |
| Subsonic password | `NAVIDROME_PASSWORD` | 'Password' | Sent as the Subsonic `p=` parameter |
| API version | `API_VERSION` | `1.16.1` | Reported as `v=` in API calls |
| Client name | `CLIENT_NAME` | `ESP32-S3-Music` | Reported as `c=` in API calls |
| Firmware version | `FIRMWARE_VERSION` | `1.0.1` | Shown in `/api/status` and the web page |
| OTA host name | `OTA_HOSTNAME` | `esp32-navidrome` | mDNS name; `<name>.local` resolves on the LAN |
| Recording bitrate | `RECORD_BITRATE` | `128` | kbit/s |
| Recording ring | `RECORD_RING_BYTES` | 1 MiB | PSRAM buffer between hook and encoder |
| Bass sample rate | `BASS_SAMPLE_RATE` | 44100 | Must match the PCM1808 clocking |
| Music volume default | `mixerMusicVolume` | 25 | 0–100 |
| Bass-in default | `mixerMicVolume` | 25 | 0–100 |
| Output default | `mixerOutputVolume` | 11 | 0–21 (the `Audio` library's 0–21 scale) |

### Touch calibration

Raw XPT2046 coordinates are mapped linearly onto the screen:

```cpp
const int16_t TOUCH_MIN_X = 200;   const int16_t TOUCH_MAX_X = 3900;
const int16_t TOUCH_MIN_Y = 200;   const int16_t TOUCH_MAX_Y = 3900;
```

If taps land away from the button you press, run a calibration sketch and
replace these four numbers.

### Build-time library patch

`scripts/patch_audio_i2s_dma.py` runs before every build and rewrites the DMA
buffer settings inside the ESP32-audioI2S library to
`dma_buf_count = 6`, `dma_buf_len = 192`. This reduces playback latency so the
bass input stays in sync with the music. The script aborts the build if the
library's source no longer matches any known pattern — update the script when
you bump the library.

---

## 6. Building and flashing

```bash
# USB flash (first time, or after changing partitions)
pio run -e esp32-s3-devkitc-1 -t upload
pio device monitor -b 115200

# Over the air (device must already be running and on the network)
pio run -e esp32-s3-ota -t upload
```

`platformio.ini` sets `upload_port = 192.168.1.183` for the OTA environment;
change it to your device's address, or use the mDNS name
`esp32-navidrome.local` on hosts with mDNS support.

### Flash layout

`board_build.partitions = default_16MB.csv` gives a 4 MB `app0`, a 4 MB
`app1` (the OTA slot) and ~7.9 MB of free data space. Flash mode is `dio`,
memory type `qio_opi` (OPI PSRAM enabled via `-DBOARD_HAS_PSRAM`).

---

## 7. First boot and start-up sequence

`setup()` runs in this order:

1. Serial console at 115200 baud; seed the RNG (`randomSeed(esp_random())`)
   for shuffle.
2. Backlight on (`TFT_BL` HIGH).
3. Start the shared SPI bus, the touch controller (rotation 1), then the TFT
   (rotation 1, no text wrap, black fill).
4. Draw the splash screen (`drawSplashScreen()`) for 2 seconds — "DON'T PANIC
   / Navidrome Client" and a quote from *The Hitchhiker's Guide to the Galaxy*.
5. Initialise the **audio output**: `audio.setBufsize(16 KiB, 1 MiB)`,
   `audio.setPinout(BCLK, LRC, DOUT)`, volume 21.
6. Allocate the bass effect buffers in PSRAM, start the PCM1808 on I2S port 1
   and create `bassTask` on core 1 (only if the ADC initialised).
7. Mount the SD card (`initSD()`) and scan the root for playable files.
8. Allocate the 1 MiB recording ring buffer in PSRAM.
9. Connect to Wi-Fi (`connectWiFi()`, up to 20 s). On failure the screen shows
   `WIFI FAILED` in red and start-up stops; the loop continues running.
10. Start the web server (port 80) and ArduinoOTA.
11. Draw the Home screen and print the READY banner to Serial.

The splash screen's red text is the only place the firmware fails "loudly" —
all other problems are reported on Serial with a `[TAG]` prefix and usually
degrade gracefully.

---

## 8. Using the touch display

### 8.1 Screen layout and navigation bar

The display is landscape, **320 × 240**. The header occupies `y = 0…37`; list
rows start at `y = 43` and are 33 px apart (5 rows visible); the navigation
bar occupies `y = 215…235`.

The navigation bar is identical on every screen and has five cells:

| Cell | Label | Action |
|---|---|---|
| 1 | **HOME** | Re-check the Navidrome connection, then open Home |
| 2 | **BACK** | Return to the previous screen (`goBack()`) |
| 3 | **MIXER** | Open the Mixer |
| 4 | **PLAYING** | Open Now Playing |
| 5 | **BASS** | Open the Bass page |

On the Home, Now Playing, Mixer and Bass screens the header carries two extra
buttons:

- **SD** (top-left, `x ≤ 45`, `y ≤ 33`) — open the SD card page.
- **RECORD** (top-right, `x ≥ 275`, `y ≤ 33`) — start/stop MP3 recording. The
  button turns red while recording.

**Touch gestures**

| Gesture | Result |
|---|---|
| Tap | Activates the item (only if the finger moved ≤ 35 px) |
| Vertical swipe on a list | Scrolls one row per 33 px dragged |
| Drag on the scrollbar (right edge, `x ≥ 298`) | Jumps proportionally through the list |
| Drag on a mixer fader | Sets the level live |
| Drag on an EQ band or effect slider | Sets the value live |
| Drag on the progress bar (Now Playing, `y 100…150`) | Seeks ("SCRUB") |

### 8.2 Home

Six rounded tiles in a 2 × 3 grid:

| Row | Left | Right |
|---|---|---|
| 1 | **ARTIST** — load artists | **PLAYLIST** — load playlists |
| 2 | **RADIO** — load internet radio stations | **LATEST** — 40 newest albums |
| 3 | **MIXER** — open mixer | **BASS** — open bass page |

If the Navidrome server cannot be reached, the message
`SERVER CONNECTION FAILED` is printed at the bottom of the Home screen.

### 8.3 Library screens

| Screen | Title bar | Tapping a row |
|---|---|---|
| Artists | `ARTISTS` | Load that artist's albums |
| Albums | `ALBUMS` | Load that album's songs |
| Songs | `SONGS` | Play the song and open Now Playing |
| Playlists | `PLAYLISTS` | Load the playlist's songs into the Songs screen |
| Radio | `RADIO` | Start the stream |
| Recently Added | `RECENTLY ADDED` | Load that album's songs |

Loading a category **stops any playback in progress**
(`stopPlaybackForLibraryRequest()`) because the fetch blocks the loop. If a
request fails you get a red `LOAD ERROR` screen or a yellow `… ERROR`
placeholder naming the failed category.

Lists cap at: 500 artists, 40 playlists, 40 albums (100 array slots),
900 songs, 40 radio stations, 100 SD files.

### 8.4 Now Playing

The title bar reads **NOW PLAYING**, **ONLINE RADIO** or **SD PLAYBACK**
depending on the source.

Layout (top to bottom):

- **Track text** — for a Navidrome song: artist (size 2), album (muted),
  title. For radio: station name plus `STATION / LIVE / bitrate` line and
  scrolling artist and song lines from the ICY metadata. Long text scrolls
  (marquee, ~2 px every 220 ms).
- **Stereo VU** (radio only, right-hand side) — vertical L and R bars with
  green/yellow/red zones, decaying 8 % every 250 ms.
- **Progress bar** (`y 120…129`) with `mm:ss / mm:ss` beneath, plus a status
  word: `PLAYING`, `PAUSED`, `BUFFERING`, `READY` or `SCRUB`.
- **Control row** (`y 155…200`), six buttons:

  | Button | Position | Action |
  |---|---|---|
  | `VOL-` | x 0–50 | Decrease output volume (0–21, one step) |
  | ⏮ | x 54–104 | Previous song / previous radio station (wraps) |
  | 🔀 shuffle | x 108–158 | Toggle shuffle; orange when on. Applies to Next only |
  | ▶ / ⏸ | x 162–212 | Play / pause |
  | ⏭ | x 216–266 | Next song / next radio station (wraps) |
  | `VOL+` | x 270–320 | Increase output volume |

Playback end handling:

- **Navidrome songs** auto-advance to the next song when the stream ends
  (unless paused). Shuffle picks a random *different* track; otherwise the
  next index is played, and the last track simply stops.
- **Radio** never auto-advances.
- **SD files** stop at the end and revert to "not playing".

### 8.5 SD Card page

Header: `SD CARD`. Five rows of playable files from the card's root folder
(`.mp3`, `.wav`, `.aac`, `.m4a`, `.flac`, `.ogg`). Long names are shortened to
34 characters with `...`.

Each row has two zones:

- **Left (x 5–237)** — tap to play the file. The screen switches to
  `SD PLAYBACK` on the Now Playing page.
- **`DEL` (x 237–299)** — tap to delete. A dialog appears:
  - **DELETE FILE?** with CANCEL / DELETE.
  - **FILE PLAYING** if the file is the one currently playing — stop playback
    first.
  - **DELETE FAILED** if the card refuses the removal.

The file list is re-scanned after a delete; scrolling uses cached data and does
not re-read the card. A file being recorded is not listed until recording
finishes.

### 8.6 Mixer page

Three horizontal faders with VU meters, drag anywhere on a row to set it:

| Row | y range | Label | Range | Effect |
|---|---|---|---|---|
| 1 | 60–94 | **MUSIC** | 0–100 | Level of the decoded music before the master fader |
| 2 | 110–144 | **BASS IN** | 0–100 | Level of the effected PCM1808 input mixed into the output |
| 3 | 160–194 | **OUTPUT** | 0–21 shown as 0–100 % | Master level (the `Audio` volume scale) |

VU meters use green (0–75 %), yellow (75–90 %) and red (> 90 %) segments and
decay 8 % every 80 ms, so they follow peaks rather than track the signal
instantly.

### 8.7 Bass page (EQ + effects)

The Bass page (`BASS` in the nav bar) is split vertically:

- **Left half (x 5–155)** — either the 5-band EQ or the selected effect's three
  sliders.
- **Right half (x 166–315)** — six coloured effect buttons.

#### Effect buttons

| Button | Colour | Behaviour |
|---|---|---|
| CLEAN | green | Clears **all** effects (`bassEffectsEnabled = 0`) and shows the EQ |
| DRIVE | orange | Toggle; also selects the slot so its sliders appear |
| FUZZ | red | Toggle + select |
| CHORUS | blue | Toggle + select |
| DELAY | purple | Toggle + select |
| REVERB | green | Toggle + select |

An enabled slot is drawn in its colour with a double white outline and a dot;
disabled slots are grey. Several effects can run at once, in the order
DRIVE → FUZZ → CHORUS → DELAY → REVERB. If the currently selected slot is
toggled off, the left panel falls back to the EQ.

#### 5-band EQ (CLEAN)

| Band | Frequency |
|---|---|
| 1 | 60 Hz |
| 2 | 250 Hz |
| 3 | 1 kHz |
| 4 | 4 kHz |
| 5 | 10 kHz |

Each band is a peaking biquad (Q = 1.0), adjustable from **−12 dB to +12 dB**
in 1 dB steps. Drag a band up/down; the numeric value is shown below the
track. A pill in the panel header toggles the whole EQ between **EQ ON** and
**EQ OFF** — gains are kept, so re-enabling restores exactly the same curve.

#### Effect controls

Selecting an enabled effect shows three sliders on the left. Each effect also
has a **preset chip** in the panel header; tap it to cycle through the presets,
which set all three sliders at once.

| Effect | Controls | Range | Presets |
|---|---|---|---|
| **DRIVE** | GAIN | ×1 – ×8 | WARM, CLASSIC, GRIND, SCOOP |
| | TONE | 0 – 100 % (12 kHz → 700 Hz low-pass) | |
| | LEVEL | −12 – +12 dB | |
| **FUZZ** | GAIN | ×1 – ×12 | FUZZ FACE, MUFF, OCTAVE, GATED |
| | BIAS | 0 – 100 % (asymmetric clipping) | |
| | LEVEL | −12 – +12 dB | |
| **CHORUS** | RATE | 1 – 50 (×0.1 Hz → 0.1–5.0 Hz) | SUBTLE, CLASSIC, SWIRL, SEASICK |
| | DEPTH | 0 – 100 % (max ~18 ms) | |
| | MIX | 0 – 100 % | |
| **DELAY** | TIME | 20 – 600 ms | SLAP, TAPE, DUB, RUNAWAY |
| | FDBK | 0 – 95 % | |
| | MIX | 0 – 100 % | |
| **REVERB** | SIZE | 0 – 100 % (scales the room taps ×1–×2) | ROOM, PLATE, HALL, SPRING |
| | DECAY | 0 – 95 % (comb feedback 0.30–0.94) | |
| | MIX | 0 – 100 % | |

Preset values are the `bassFxModels` table in the source; compare, for example,
REVERB's four tap sets in `bassReverbTapSets` — ROOM uses short dense combs,
HALL long taps, SPRING short uneven all-passes for a metallic ring.

DRIVE and FUZZ only process the **low band** (below ~250 Hz, one-pole
crossover); the untouched upper band is added back so the top end stays clean.

---

## 9. Web interface and HTTP API

The built-in web server listens on **port 80**. Its address is printed at
boot: `[WEB] http://<device-ip>/`. The page is dark-themed, mobile-first, and
polls the device once per second.

### Web page functions

- Source / screen / title / detail, play state badge and bitrate.
- Seek slider, **Prev / Play-Pause / Next / Shuffle / Record** buttons.
- **Music**, **Bass in** and **Output** sliders (debounced 120 ms).
- Effect toggles, EQ bypass pill, preset chip, and live EQ / effect sliders.
- Navigation buttons: Home, Back, Now Playing, SD, Mixer, Bass.
- **Recorded Tracks** list, refreshed every 5 s, with download links.

### Endpoints

| Method | Path | Purpose |
|---|---|---|
| GET | `/` | The web UI (HTML stored in flash as `WEB_UI`) |
| GET | `/api/status` | JSON status snapshot |
| GET | `/api/recordings` | JSON array of recording files on the SD card |
| GET | `/api/action?action=…` | Remote control commands (204 No Content) |
| GET | `/download?name=/RECORD_0001.mp3` | Download a recording as `audio/mpeg` |

#### `/api/status`

```json
{
  "screen": "NOW PLAYING",
  "source": "Navidrome",
  "title": "Song title",
  "detail": "Artist - Album",
  "state": "PLAYING",
  "playing": true,
  "recording": false,
  "musicVolume": 25,
  "bassVolume": 25,
  "outputVolume": 11,
  "bassMonitor": 25,
  "bassEffects": [true, false, false, false, false, false],
  "bassEq": [0, 0, 0, 0, 0],
  "bassEqEnabled": true,
  "bassFx": [[0,0,0],[3,50,0],[6,50,0],[8,40,40],[60,35,35],[60,40,30]],
  "bassSelected": 0,
  "models": [["","","",""],["WARM","CLASSIC","GRIND","SCOOP"], "…"],
  "modelSel": [0, 1, 1, 1, 1, 1],
  "current": 42,
  "duration": 213,
  "bitrate": "192",
  "firmware": "1.0.1"
}
```

- `state` is one of `RECORDING`, `PLAYING`, `PAUSED`, `READY`.
- `bassEffects[0]` is `true` when **no** effect is enabled (CLEAN).
- `screen` is the human name of the current screen (`HOME`, `NOW PLAYING`,
  `SD`, `PLAYLISTS`, `ARTISTS`, `ALBUMS`, `SONGS`, `RADIO`, `RECENT`,
  `MIXER`, `BASS`).

#### `/api/action`

| Query | Effect |
|---|---|
| `action=home` / `back` / `nowplaying` / `sd` / `mixer` / `mic` | Change screen (`mic` = Bass page) |
| `action=playpause` | Toggle play/pause |
| `action=next` / `prev` | Next / previous song or radio station |
| `action=shuffle` | Toggle shuffle |
| `action=record` | Toggle MP3 recording |
| `action=seek&value=<seconds>` | Seek within the current track |
| `action=volume&value=<0-21>` | Set master volume |
| `action=mixer&channel=music|bass|output&value=<n>` | Set a mixer level |
| `action=mixer&channel=effect&value=<0-5>` | Same as tapping an effect button |
| `action=mixer&channel=eq<band>&value=<dB>` | Set an EQ band (−12…+12) — e.g. `eq0` |
| `action=mixer&channel=eqenable&value=0|1` | Bypass / enable the EQ |
| `action=mixer&channel=fx<effect><param>&value=<n>` | Set an effect parameter, `fx41` = DELAY feedback |
| `action=mixer&channel=sel<slot>` | Select the slot the web editor mirrors |
| `action=mixer&channel=model&effect=<slot>&value=<preset>` | Pick a preset |

If the Now Playing controls are on screen, they are redrawn after every action
so the display and the web page do not diverge.

#### `/api/recordings`

Returns `[{"name":"/RECORD_0001.mp3","size":123456}, …]`. The file currently
being recorded is excluded; the response carries `Cache-Control: no-store`.

#### `/download`

Only files whose name starts with `/RECORD_`, ends with `.MP3` and contains no
`..` may be downloaded (403 otherwise). Missing files return 404.

---

## 10. Recording (MP3)

Recording captures **everything that leaves the output** — music, radio or SD
playback, plus the mixed-in bass — and encodes it to MP3 at **128 kbit/s**,
stereo, using the sample rate of the current stream (clamped to 8–48 kHz;
48 kHz if unavailable).

**File naming** — the highest existing `/RECORD_NNNN.mp3` is found and the next
number is used, so gaps are filled rather than appended. After
`/RECORD_9999.mp3` the name becomes `/RECORD_FULL.mp3`.

**How it works**

1. `audio_process_i2s()` applies a +10 % record gain, writes the PCM into a
   1 MiB lock-free ring buffer in PSRAM and counts `cbCalls` / `cbFrames`.
2. `recordingTask` (32 KiB stack, core 0, priority 1, created on demand) pops
   data in 4 KiB blocks, encodes it with the Shine MP3 encoder and pushes the
   output through `BufferedFileOut`, which batches the encoder's small frames
   into 16 KiB SD writes.
3. Every 2 seconds the file is flushed, so an interrupted recording is still
   playable.
4. On stop, the ring is drained, the encoder is finalised (`mp3Encoder.end()`),
   the file is closed and diagnostics are printed (dropped bytes, hook calls).

**Rules and behaviour**

- Starting a recording requires the SD card, the ring buffer, an active
  playback stream and no recorder task already running.
- Recording is **stopped automatically** when you start another song, a radio
  station or an SD file, because the sample rate can change.
- Dropped bytes (ring overrun) are counted and reported on Serial; they
  indicate the SD card cannot keep up.
- While recording, the current file is hidden from the SD page and from the
  download list.

---

## 11. Over-the-air firmware updates

`startOTA()` configures ArduinoOTA with the hostname `esp32-navidrome` and no
password (keep it to a trusted LAN, or add `ArduinoOTA.setPassword()`), then
calls `ArduinoOTA.begin()`. `handleOTA()` is polled from `loop()` and starts
OTA automatically once Wi-Fi is up.

On an update start the decoder and any recording are stopped, because flash
writes stall I2S. Progress and any error (auth, begin, connect, receive, end)
are printed to Serial at 115200 baud.

Upload with:

```bash
pio run -e esp32-s3-ota -t upload
```

ArduinoOTA uses its own TCP connection (port 3232), so no part of the update
travels through the web server. There is deliberately **no HTTP `/update`
endpoint**: `WebServer`'s request parser drops the socket during a
firmware-sized upload.

---

## 12. Signal flow and architecture

```
 Navidrome / Radio ──HTTP──► ESP32-audioI2S decoder ──► I2S port 0 ──► PCM5101
 SD file ───────────SD────►        (music PCM)             ▲
                                                           │
 PCM1808 ──I2S port 1──► bassTask (core 1)                 │
                          │  EQ (5 × biquad)               │
                          │  DRIVE/FUZZ (low band)         │
                          │  CHORUS/DELAY/REVERB (PSRAM)   │
                          ▼                                │
                  bass mix ring (4 KiB, mono) ──► audio_process_i2s hook:
                                                 music × musicVol × outputVol
                                               + bass × bassIn × 6.5, clipped
                                                           │
                                                     outBuff ──► recorder ring
                                                                    │
                                                          recordingTask (core 0)
                                                                    ▼
                                                     MP3EncoderShine ──► SD
```

**Threads**

| Task | Core | Created | Role |
|---|---|---|---|
| `loop` / Arduino | 1 | boot | UI, touch, web server, OTA, navigation |
| `audio.loop()` (library) | — | boot | Decoder, network streaming, I2S output; calls the I2S hook |
| `bassTask` | 1 | boot (if PCM1808 OK) | Capture, EQ, effects, push into the mix ring |
| `recordingTask` | 0 | on demand | Drain the record ring, encode, write SD |

**Lock-free handoffs** — both ring buffers (recording and bass mix) use `volatile` indices plus
`__sync_synchronize()` and a single producer / single consumer. Parameter
changes (EQ gains, effect values, presets) are published through revision
counters (`bassEqRevision`, `bassFxRevision`) and snapshotted once per block by
`bassTask`, so a fader move can never tear a block.

**Realtime constraints** — the only non-realtime work (allocating and zeroing
the reverb network) happens between blocks in `bassReverbRebuildNetwork()`,
never inside the per-sample loop.

---

## 13. Function reference

Grouped by area, in the order they appear in `src/main.cpp`. "Returns" is
listed where the value matters.

### 13.1 Utilities and helpers

| Function | Description |
|---|---|
| `bool inButton(const Button& b, int16_t x, int16_t y)` | Hit-test for a rectangular button. Returns `true` when (x, y) lies inside `b`. |
| `String truncateText(const String& text, uint8_t maxChars)` | Shortens text to `maxChars`, replacing the tail with `...`. |
| `String getSDDisplayName(const String& path)` | Returns the file name without directory, truncated to 34 characters. |
| `bool isSupportedAudioFile(const String& filename)` | Case-insensitive check for `.mp3 .wav .aac .m4a .flac .ogg`. |
| `void drawCentred(const char* text, int16_t y, uint8_t size, uint16_t colour)` | Prints centred horizontally at size 1/2/3 (splash screen). |
| `bool connectWiFi()` | Connects as a station for up to 20 s; prints the IP; returns success. |
| `bool checkNavidromeConnection()` | Calls `ping` and validates `status == "ok"`; used by Home. |
| `void bassSaturate` / `bassCrossoverSplit` / `bassDelayRead` | Inline DSP helpers (see §13.6). |

### 13.2 Boot, loop and lifecycle

| Function | Description |
|---|---|
| `void setup()` | Full start-up sequence (see §7). |
| `void loop()` | Services `audio.loop()`, the web server and OTA; redraws Now Playing controls when playback state changes; handles radio metadata, song auto-advance, SD end-of-file, the record indicator, progress bars, VU decay, the mixer meters and the whole touch state machine (tap/swipe/drag detection with a 1 ms yield). |
| `void drawSplashScreen()` | Draws the boot splash for 2 s. |

### 13.3 Screen drawing

| Function | Description |
|---|---|
| `void drawHeader(const char* title)` | Fills the 38 px header band and centres the title; adds the SD and RECORD buttons on Home, Mixer and Bass. |
| `void drawHeaderButtons()` | Draws the SD (top-left) and RECORD (top-right) buttons; RECORD is red while recording. |
| `void drawHome()` | Draws the six-tile Home grid and the connection-error message. |
| `void drawNavigationButtons()` | Draws the five-cell bottom navigation bar. |
| `void drawCategoryPlaceholder(const char* title)` | "COMING SOON" screen used when a category loads nothing. |
| `void drawLoadError(const char* title)` | Red "LOAD ERROR" screen used when a library request fails. |
| `void drawListScreen(Screen screen, const char* title)` | Generic list screen (header + list + nav). |
| `void drawPlaylists()`, `drawArtists()`, `drawAlbums()`, `drawRecentAlbums()`, `drawSongs()`, `drawRadioStations()` | Thin wrappers over `drawListScreen()` with the right screen enum and title. |
| `void drawListArea()` | Draws the five visible rows for the current list screen. |
| `void drawListScrollbar(int itemCount, int offset)` | Draws the scrollbar and proportional thumb at `x 304` (hidden if ≤ 5 items). |
| `void drawSD(bool reload = true)` | SD page; `reload = false` redraws from cached data (used while scrolling). |
| `void drawSDDialog()` | Confirm / playing / error delete dialog. |
| `void drawNowPlaying()` | Now Playing screen for radio, SD or Navidrome sources. |
| `void drawNowPlayingControls()` | Six transport buttons (VOL-, prev, shuffle, play/pause, next, VOL+), the volume readout and a thin volume VU strip. |
| `void drawPlaybackProgress()` | Progress bar, time readout and status word. |
| `void drawRadioMetadata()` | Station/artist/song marquee block plus LIVE and bitrate line. |
| `void drawMarqueeText(...)` | Scrolls text wider than `maxWidth` (2 px/220 ms) and wraps the repeat. |
| `void drawStereoVu()` / `drawStereoVuBar(int16_t x, uint8_t value)` | Vertical L/R meters with green/yellow/red zones. |
| `void drawMixer()` / `drawMixerSlider()` / `drawMixerMeter()` / `redrawMixerFader(uint8_t fader)` / `updateMixerFader(uint8_t fader, int16_t x)` | Mixer page: full draw, individual fader and meter, redraw one fader, and map a touch x to a level. |
| `void drawMic()` | Bass page: left panel + effect column + nav bar. |

### 13.4 Touch handling and navigation

| Function | Description |
|---|---|
| `void handleTouch(int16_t x, int16_t y)` | Dispatches a completed tap for the current screen (Home, Mixer, Bass, SD, lists, Now Playing). |
| `void handleNavTouch(int16_t x)` | Bottom-bar tap routing (Home / Back / Mixer / Playing / Bass). |
| `void goBack()` | Returns to `previousScreen`, then resets it to Home. |
| `bool isListScreen()` | `true` for Playlists, Artists, Albums, Songs, Radio, Recent and SD. |
| `int listCount()` | Number of items in the current list. |
| `int* listOffsetPtr()` | Pointer to the current list's scroll offset (or `nullptr`). |
| `void redrawList()` | Redraws the current list (SD uses `drawSD(false)`). |
| `void scrollCurrentList(int direction)` | Moves the offset by `direction` rows, clamped. |
| `void setListOffsetFromScrollbar(int16_t y)` | Converts a touch on the scrollbar into an offset. |
| `void requestDeleteSDFile(int index)` / `void confirmDeleteSDFile()` / `void cancelSDDelete()` | SD delete confirmation flow. |
| `void updateMixerFader(uint8_t fader, int16_t x)` | Applies a fader touch: music/bass map 0–100, output maps 0–21. |

### 13.5 Navidrome client

| Function | Description |
|---|---|
| `String makeApiURL(const String& endpoint)` | Builds `http://host:port/rest/<endpoint>&u=…&p=…&v=…&c=…&f=json&maxBitRate=320&format=mp3&estimateContentLength=true`. |
| `bool navidromeRequest(const String& endpoint, String& response)` | Blocking GET with 5 s connect / 10 s read timeout; accumulates the response with a 10 s stall guard. Returns success. |
| `void readSongArray(JsonArray songList)` | Copies `id, title, artist, album, duration` into `songs[]` (max 900). |
| `bool loadArtists()` | `getArtists` with a JSON filter (streaming deserialisation). Max 500. |
| `bool loadPlaylists()` | `getPlaylists`. Max 40. |
| `bool loadPlaylistSongs(String playlistID)` | `getPlaylist`; streams the response into a 2 MiB PSRAM buffer via `PsramResponseStream` (up to 60 s timeout) and parses with a filter. |
| `bool loadRadioStations()` | `getInternetRadioStations`. Max 40. |
| `bool loadRecentAlbums()` | `getAlbumList2?type=newest&size=40`. |
| `bool loadAlbums(String artistID)` | `getArtist`; up to 40 albums. |
| `bool loadSongs(String albumID)` | `getAlbum`; reads all songs. |
| `void stopPlaybackForLibraryRequest()` | Stops current playback before a blocking library fetch. |
| `void reportNavidromePlayback(bool submission)` | Sends `scrobble?...&submission=true|false`; "now playing" once per song, "submission" when it finishes. |
| `String webTitle()` / `String webDetail()` | Title/detail strings for the web UI (radio, SD or selected song). |

### 13.6 Audio playback

| Function | Description |
|---|---|
| `void playSong(int index)` | Scrobbles the previous track, resets playback flags, builds the stream URL, and connects. |
| `void playNextSong()` | Advances by one, or picks a random different song when shuffle is on; stops at the last track. |
| `void playRadioStation(int index)` | Clears metadata, sets `nowPlayingIsRadio`, connects to the station's `streamUrl`. |
| `void playSDFile(int index)` | Sets SD flags, stops the current stream, `audio.connecttoFS(SD, path)`, opens Now Playing. |
| `void audio_process_i2s(int16_t* outBuff, uint16_t validSamples, uint8_t bitsPerSample, uint8_t channels, bool* continueI2S)` | The output hook. Applies music, master and bass gains, clips, updates all VU values, and in record mode applies the record gain and pushes into the record ring. Handles 16-bit mono or stereo only. |
| `void audio_showstreamtitle(const char* title)` | ICY title callback; splits "Artist - Title" into the two fields and marks the metadata dirty. |
| `void audio_showstation(const char* station)` / `audio_bitrate(...)` | Store station name / bitrate and request a redraw. |
| `void audio_icyurl(...)` / `audio_lasthost(...)` / `audio_info(...)` | Logging callbacks for the ESP32-audioI2S library. |
| `String webTitle()`, `webDetail()` | Source-aware labels for status output. |

### 13.7 SD card

| Function | Description |
|---|---|
| `bool initSD()` | Mounts the card at 20 MHz, reports size in MB, sets `sdReady`, loads the file list. Returns success. |
| `void loadSDFileList()` | Scans the root folder, stores up to 100 playable files, skips the file being recorded, clamps the offset. |
| `String getSDDisplayName(const String& path)` | Short display name (≤ 34 chars). |
| `String makeRecordingFilename()` | Finds `/RECORD_0001.mp3` … `/RECORD_9999.mp3` and returns the next free number (`/RECORD_FULL.mp3` when exhausted). |

### 13.8 Recording

| Function | Description |
|---|---|
| `size_t recordAvailable()` | Bytes currently queued in the record ring. |
| `bool recordPush(const uint8_t* data, size_t length)` | Producer side (called from the I2S hook). Adds `recordingDroppedBytes` and refuses when full. |
| `size_t recordPop(uint8_t* destination, size_t maximum)` | Consumer side; copies out up to `maximum` bytes, returns the amount. |
| `bool startRecording()` | Validates SD, ring and playback state; reads the current sample rate and channel count; resets counters; creates `recordingTask` in PSRAM-safe form on core 0. |
| `void stopRecording()` | Requests a stop; the task drains, finalises and deletes itself. |
| `void toggleRecording()` | Start if idle, stop otherwise (touch/Web/`action=record`). |
| `void recordingTask(void*)` | State machine: open file for the current number, set up `MP3EncoderShine` at 128 kbit/s, pop ≥ 4 KiB blocks → encode, flush every 2 s, drain and finalise on stop, log diagnostics, free buffers, `vTaskDelete`. |
| `class BufferedFileOut : public Print` | `begin(File, size)`, `write()`, `flush()`, `close()` — batches encoder frames into 16 KiB `ps_malloc` writes. |

### 13.9 Bass input: capture, EQ, effects, mixing

| Function | Description |
|---|---|
| `bool initBassInput()` | Configures I2S port 1 in master RX mode: 44.1 kHz, 32-bit, MCLK on `BASS_I2S_SCK` from the APLL at 256 × fs, 3 DMA buffers of 208 bytes. Returns `false` on failure (fault-safe, no boot loop). |
| `bool initBassEffectBuffers()` | Allocates and clears the chorus (2048 samples) and delay (24576 samples) lines in PSRAM (~104 KB). |
| `void bassTask(void* parameter)` | Runs forever on core 1. Per block: read a few ms of frames, refresh EQ coefficients when `bassEqRevision` changed, snapshot effect parameters, rebuild the reverb network if the model changed, then per sample take the top 16 bits of the left word → EQ → effects → mono push into the mix ring, update the bass VU. |
| `static void bassReverbRebuildNetwork(uint8_t model)` | Builds the comb/all-pass taps for ROOM/PLATE/HALL/SPRING, allocating once (PSRAM) and zeroing on every model change. Called by `bassTask` between blocks. |
| `bool setBassEqGain(uint8_t band, int gainDb)` | Stores a clamped −12…+12 dB gain and bumps `bassEqRevision`. Returns whether anything changed. |
| `static void bassEqUpdateCoefficients(const int8_t* gains)` | Recomputes the five peaking-biquad coefficient sets (identity when a band is 0 dB) and clears that band's state. |
| `static int32_t bassEqProcess(int32_t input)` | Runs the active bands in series; bypass returns the sample untouched and resets all states. |
| `bool toggleBassEq()` | Flips the EQ bypass flag, keeping the gains. |
| `void setBassEffect(uint8_t effect)` | CLEAN clears all effects; others XOR their bit and select the slot as the one the left panel edits. |
| `bool setBassFxParam(uint8_t effect, uint8_t param, int value)` | Clamps to the parameter's spec, writes the shared value, bumps `bassFxRevision`. |
| `bool setBassFxModel(uint8_t effect, uint8_t model)` | Applies a preset by writing all three parameters (REVERB also triggers a network rebuild). |
| `void nextBassFxModel(uint8_t effect)` | Cycles the slot's preset chip. |
| `static void bassFxLoadRuntime(BassFxRuntime&, uint8_t enabled)` | Copies the enabled bitmap and all parameters into a local snapshot. |
| `static int32_t bassEffectsSample(...)` | One sample through DRIVE → FUZZ → CHORUS → DELAY → REVERB, always saturating. |
| `void bassMixPush(const int16_t*, size_t)` / `int16_t bassMixPull(float step)` | Lock-free mono ring; push drops the oldest data if the consumer stalls, pull linearly interpolates and advances the playhead by the rate ratio. |
| `static const char* bassFxModelName(...)` / `static bool bassFxHasModels(...)` | Preset name lookup and "does this slot have presets" test. |
| `static int16_t bassFxKnobX(...)` / `int16_t bassFxSliderY(...)` / `static uint8_t bassFxVisibleRows()` / `int8_t bassFxParamAtTouch(...)` / `bool setBassFxFromTouch(...)` | Layout and touch mapping for the effect sliders. |
| `void drawBassEq()` / `void drawBassEqChip()` / `bool bassEqChipAtTouch(...)` / `int8_t bassEqBandAtX(...)` / `bool setBassEqFromTouch(...)` | EQ panel drawing and touch mapping. |
| `void drawBassEffectButtons()` / `int16_t bassEffectButtonY(...)` | Right-hand effect column. |
| `void drawBassFxPanel()` / `void drawBassLeftPanel()` / `void drawBassFxSlider(...)` / `void drawBassFxModelChip(...)` / `bool bassFxModelChipAtTouch(...)` | Left-hand effect editor and preset chip. |

### 13.10 Web server

| Function | Description |
|---|---|
| `void setupWebServer()` | Registers `/`, `/api/status`, `/api/recordings`, `/api/action`, `/download`, a 404 handler, and starts listening. |
| `void webStatus()` | Serialises the status JSON (see §9). |
| `void webRecordings()` | Lists `RECORD_*.MP3` files with sizes. |
| `void webAction()` | Parses `action` and its parameters and drives the same functions the touch UI uses, then redraws the relevant widgets. |
| `void webDownload()` | Validates the name and streams the file with `Content-Disposition: attachment`. |

### 13.11 OTA

| Function | Description |
|---|---|
| `void startOTA()` | Sets the hostname, installs `onStart` (stop audio + recording), `onEnd`, `onProgress` (Serial percentage) and `onError` (named messages), then `ArduinoOTA.begin()`. Idempotent. |
| `void handleOTA()` | Starts OTA lazily when Wi-Fi is up, then services `ArduinoOTA.handle()`. |

---

## 14. Data structures and constants

### Enumerations

| Type | Values |
|---|---|
| `Screen` | `SCREEN_HOME, SCREEN_PLAYLISTS, SCREEN_ARTISTS, SCREEN_ALBUMS, SCREEN_SONGS, SCREEN_RADIO, SCREEN_RECENT, SCREEN_NOW_PLAYING, SCREEN_SD, SCREEN_MIXER, SCREEN_MIC` (`SCREEN_MIC` is the Bass page) |
| `SDDialog` | `SD_DIALOG_NONE, SD_DIALOG_CONFIRM_DELETE, SD_DIALOG_ERROR, SD_DIALOG_PLAYING` |
| `BassEffect` | `BASS_FX_CLEAN, BASS_FX_DRIVE, BASS_FX_FUZZ, BASS_FX_CHORUS, BASS_FX_DELAY, BASS_FX_REVERB, BASS_FX_COUNT` |
| `BassFxParam` | `BASS_FX_PARAM_A, BASS_FX_PARAM_B, BASS_FX_PARAM_C` |

### Records

| Type | Fields |
|---|---|
| `NavArtist` | `id, name` |
| `NavAlbum` | `id, name` |
| `Song` | `id, title, artist, album, duration` (seconds) |
| `Playlist` | `id, name, songCount` |
| `RadioStation` | `id, name, streamUrl` |
| `Button` | `x, y, w, h` |
| `BassFxParamSpec` | `label, minValue, maxValue, unit` |
| `BassFxModel` | `name, params[3]` |
| `BassReverbModelSpec` | `comb[4], allPass[2], combCount, allPassCount` |
| `BassFxRuntime` | Per-block snapshot of enabled flags, all 15 parameters and the reverb model |
| `BassEqCoefficients` / `BassEqState` | Biquad coefficients / delay-line state per band |

### Key arrays

| Array | Size | Purpose |
|---|---|---|
| `artists[]`, `playlists[]`, `albums[]`, `songs[]`, `radios[]` | 500 / 40 / 100 / 900 / 40 | Library storage |
| `sdFiles[]` | 100 | Playable SD file paths |
| `bassEqGainDb[]` | 5 | Live EQ gains |
| `bassFxParams[][]` / `bassFxModels[][]` / `bassFxModel[]` | 6 × 3 / 6 × 4 × 3 / 6 | Effect values, presets, selected preset |
| `bassReverbTapSets[]` | 4 | Comb/all-pass lengths per reverb model |

### UI palette

| Constant | RGB565 | Use |
|---|---|---|
| `UI_BACKGROUND` | `0x0841` | Page background |
| `UI_HEADER` | `0x11A6` | Header band |
| `UI_PANEL` | `0x18E3` | Rows, fader rails |
| `UI_PANEL_EDGE` | `0x2A89` | Panel borders |
| `UI_ACCENT` | `0x05B9` | Highlights, filled bars |
| `UI_MUTED` | `0x7BEF` | Secondary text |

---

## 15. Serial diagnostics reference

Connect at **115200 baud**. Messages are prefixed by subsystem:

| Prefix | Meaning |
|---|---|
| `[SD]` | Mount result, card size, file count, delete results |
| `[AUDIO]` | I2S pin setup, stream connect result |
| `[NAVIDROME]` | HTTP errors, response byte counts, ping and scrobble results |
| `[WEB]` | Web server address |
| `[REC]` | Recording lifecycle, encoder statistics, dropped bytes |
| `[BASS]` | ADC init, effect buffers, reverb model selection, EQ/effect changes |
| `[RADIO]` | Bitrate, ICY URL, last host |
| `[OTA]` | Update start, progress, errors |

Typical success banner:

```
==============================
READY
SD: READY
==============================
```

---

## 16. Troubleshooting

| Symptom | Likely cause | Fix |
|---|---|---|
| Screen stays black | Backlight pin / `TFT_BL` wiring, or SPI pins | Check GPIO 7 is driven high and that pins 10/9/8/12/11/13 match your board |
| `WIFI FAILED` on screen | SSID/password wrong or out of range | Update `WIFI_SSID` / `WIFI_PASSWORD`; the device stops after 20 s |
| `SERVER CONNECTION FAILED` on Home | Navidrome unreachable or bad credentials | Check `NAVIDROME_HOST/PORT/USER/PASSWORD`; try `/rest/ping` in a browser |
| `LOAD ERROR` after tapping a category | API returned an error or JSON failed to parse | Check the `[NAVIDROME]` Serial lines |
| `PLAYLIST ERROR` / empty playlist | 2 MiB PSRAM buffer could not be allocated, or the playlist is empty | Verify PSRAM is enabled (`qio_opi`, `BOARD_HAS_PSRAM`) |
| `[SD] Mount FAILED` | Card format, wiring, or too high a clock | Reformat FAT32; lower `SD_SPI_SPEED` |
| Recordings missing from the list | Still recording (hidden until finished) or named differently | Check Serial `[REC] File: …` |
| `[REC] Dropped bytes` climbing | SD write speed too low | Use a faster card (Class 10 / U1+) |
| No bass audio | PCM1808 not initialised or I2S pins wrong | Check `[BASS] PCM1808 I2S …` line and the SCK/BCK/LRC/DIN pins |
| Bass out of tune | Output rate ≠ 44.1 kHz with wrong playhead ratio | Confirm `audio.getSampleRate()` matches the stream |
| Touches land off-target | Calibration | Adjust `TOUCH_MIN/MAX_X/Y` |
| OTA fails with "auth" | Password set on the device but not supplied | Add `ArduinoOTA.setPassword()` and `upload_flags = --auth=…` |
| Web page shows `OFFLINE` | Device not connected | Check the Serial IP and that port 80 is reachable |

---

## 17. Customising the firmware

| Want to… | Change |
|---|---|
| Use a different Wi-Fi network | `WIFI_SSID`, `WIFI_PASSWORD` |
| Point at another server | `NAVIDROME_HOST`, `NAVIDROME_PORT`, credentials |
| Change the device's OTA name | `OTA_HOSTNAME` (and `upload_port` in `platformio.ini`) |
| Change the displayed version | `-DFIRMWARE_VERSION=\"…\"` in `platformio.ini` |
| Record at a different bitrate | `RECORD_BITRATE` (Shine supports 32/64/96/128/160/192 kbit/s) |
| Change the after-recording gain | `recordGain` in `audio_process_i2s()` |
| Change the bass mix headroom | `BASS_MIX_TRIM` |
| Add an effect or preset | Extend `BassEffect`, `bassEffectNames`, `bassEffectColours`, `bassFxParamSpecs`, `bassFxModels`, and handle the new slot in `bassEffectsSample()` |
| Change reverb voicings | `bassReverbTapSets` |
| Move pins | The `#define` block at the top |
| Change list capacities | Array sizes (`artists[500]`, `songs[900]`, …) |
| Change the recording ring size | `RECORD_RING_BYTES` (must fit in PSRAM together with the other buffers) |

After a change, rebuild and flash. Library headers included by this file are
pinned in `platformio.ini`; keep the DMA patch script in sync if you bump
ESP32-audioI2S.

---

## 18. Limitations and known constraints

- **No settings persistence.** Volumes, EQ and effect settings are RAM-only
  and reset to the compiled defaults on reboot (NVS is not used).
- **Blocking library requests.** Opening Artists, Playlists, Radio, Recent or
  a playlist stops playback while the JSON is fetched; the UI is unresponsive
  during that time.
- **Fixed list capacities** (500 artists, 900 songs, 40 playlists/albums/stations,
  100 SD files). Anything beyond is silently ignored.
- **Library browsing is two levels deep** (artist → album → songs). There is
  no search, no album art and no visible sort order beyond what Navidrome
  returns.
- **Tracks come back as MP3**, 320 kbit/s maximum (`format=mp3&maxBitRate=320`).
- **Now Playing is drawn by the main loop.** If you navigate away from the Now
  Playing screen mid-track, auto-advance and scrobbling still work, but the
  progress bar is not updated until you return.
- **Shuffle affects only "Next"**, not the existing queue.
- **SD playback is root-folder only**, flat (no folders).
- **Recording requires active playback** and stops automatically when the
  source changes.
- **The record gain is applied in place** on the output buffer, so recorded
  audio is ~10 % hotter than what you hear.
- **ArduinoOTA has no password** by default — do not expose the device to an
  untrusted network.
- **The web UI is served from flash** as a single literal; editing it means
  editing `WEB_UI` (no SPIFFS/LittleFS filesystem is used).
- **Subscription modes are not implemented** (`SCREEN_SONGS`, `SCREEN_ALBUMS`
  etc. are always loaded from the API, never cached between sessions).

---

*Manual generated from `src/main.cpp` and `platformio.ini`. The code is the
authoritative reference for any behaviour described here; line numbers and
values above correspond to firmware `1.0.1`.*
