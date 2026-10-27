#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <WebServer.h>

#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <XPT2046_Touchscreen.h>

#include "Audio.h"

// MP3 recording
#include "AudioTools.h"
#include "AudioTools/AudioCodecs/CodecMP3Shine.h"
// Bass input (PCM1808 ADC) + tuner FFT.
// codec-shine's types.h defines SQRT2 as a macro while audio-tools' FFTReal.h
// declares it as a constant, so drop the macro before pulling in the FFT.
#include "AudioTools/CoreAudio/AudioI2S/I2SStream.h"
#undef SQRT2
#include "AudioTools/FFT/AudioRealFFT.h"

// ILI9341 + XPT2046 + PCM5101 + SD CARD + MP3 RECORDING
// ---------------- TFT ----------------
#define TFT_CS      10
#define TFT_DC       9
#define TFT_RST      8
#define TFT_BL       7

#define T_CLK       12
#define T_DIN       11
#define T_DO        13

// ---------------- TOUCH ----------------
#define T_CS         6
#define T_IRQ        4

// ---------------- SD ----------------
#define SD_CS        5
#define SD_SPI_SPEED 20000000

// ---------------- PCM5101 I2S ----------------
#define I2S_SCK     14
#define I2S_BCLK    16
#define I2S_LRC     15
#define I2S_DOUT    17

// ---------------- PCM1808 I2S (BASS INPUT) ----------------
#define BASS_I2S_SCK    21
#define BASS_I2S_BCLK    1
#define BASS_I2S_LRC     2
#define BASS_I2S_DIN    18
// ---------------- WIFI ----------------
const char* WIFI_SSID     = "eir23925273";
const char* WIFI_PASSWORD = "S2NbdXJUGb";


// ---------------- NAVIDROME ----------------
const char* NAVIDROME_HOST = "192.168.1.6";
const uint16_t NAVIDROME_PORT = 4533;

const char* NAVIDROME_USER = "ESP32";
const char* NAVIDROME_PASSWORD = "YuiHjkBn9!";

const char* API_VERSION = "1.16.1";
const char* CLIENT_NAME = "ESP32-S3-Music";


// ---------------- OBJECTS ----------------
Adafruit_ILI9341 tft(&SPI, TFT_DC, TFT_CS, TFT_RST);
XPT2046_Touchscreen touch(T_CS, T_IRQ);
Audio audio;
WebServer webServer(80);

// ---------------- TOUCH CALIBRATION ----------------
const int16_t TOUCH_MIN_X = 200;
const int16_t TOUCH_MAX_X = 3900;
const int16_t TOUCH_MIN_Y = 200;
const int16_t TOUCH_MAX_Y = 3900;

#define SCREEN_W 320
#define SCREEN_H 240

// ---------------- UI COLOURS ----------------
const uint16_t UI_BACKGROUND = 0x0841;
const uint16_t UI_HEADER     = 0x11A6;
const uint16_t UI_PANEL      = 0x18E3;
const uint16_t UI_PANEL_EDGE = 0x2A89;
const uint16_t UI_ACCENT     = 0x05B9;
const uint16_t UI_MUTED      = 0x7BEF;

// ---------------- SCREENS ----------------
enum Screen
{
    SCREEN_HOME, SCREEN_PLAYLISTS, SCREEN_ARTISTS, SCREEN_ALBUMS, SCREEN_SONGS,
    SCREEN_RADIO, SCREEN_RECENT, SCREEN_NOW_PLAYING, SCREEN_SD, SCREEN_MIXER, SCREEN_MIC
};

Screen currentScreen  = SCREEN_HOME;
Screen previousScreen = SCREEN_HOME;

// ---------------- DATA ----------------
struct NavArtist   { String id; String name; };
struct NavAlbum    { String id; String name; };
struct Song        { String id; String title; String artist; String album; uint32_t duration; };
struct Playlist    { String id; String name; uint16_t songCount; };
struct RadioStation{ String id; String name; String streamUrl; };

NavArtist    artists[500];
Playlist     playlists[40];
NavAlbum     albums[40];
Song         songs[700];
RadioStation radios[40];

int artistCount = 0, playlistCount = 0, albumCount = 0, songCount = 0, radioCount = 0;
int selectedArtist = -1, selectedAlbum = -1, selectedSong = -1, selectedRadioIndex = -1;

bool shufflePlayback = false;
bool songHasStarted = false;
bool userPaused = false;
bool autoAdvanceHandled = false;
bool nowPlayingIsRadio = false;
bool navidromeNowPlayingReported = false;

// ---------------- RADIO METADATA ----------------
String nowPlayingRadioArtist, nowPlayingRadioSong, nowPlayingRadioName;
String nowPlayingRadioTitle, nowPlayingRadioStation, nowPlayingRadioMetadata;
String nowPlayingBitrate = "";
int16_t nowPlayingArtistScroll = 0;
int16_t nowPlayingAlbumScroll = 0;
int16_t nowPlayingTitleScroll = 0;
int16_t nowPlayingStationScroll = 0;
uint32_t nowPlayingArtistScrollMs = 0;
uint32_t nowPlayingAlbumScrollMs = 0;
uint32_t nowPlayingTitleScrollMs = 0;
uint32_t nowPlayingStationScrollMs = 0;
volatile bool radioMetadataDirty = false;
bool progressScrubbing = false;
int16_t lastProgressScrubX = -1;
uint32_t lastProgressScrubTime = 0;

// ---------------- LIST OFFSETS ----------------
int artistOffset = 0, playlistOffset = 0, albumOffset = 0, songOffset = 0, radioOffset = 0;

// ---------------- SD ----------------
#define MAX_SD_FILES 100
String sdFiles[MAX_SD_FILES];
int sdFileCount = 0;
int sdOffset = 0;
bool sdReady = false;

String currentSDFilePath = "";
bool sdPlaybackActive = false;

enum SDDialog { SD_DIALOG_NONE, SD_DIALOG_CONFIRM_DELETE, SD_DIALOG_ERROR, SD_DIALOG_PLAYING };
SDDialog sdDialog = SD_DIALOG_NONE;
int sdDeleteIndex = -1;
String sdDialogFilename = "";

// ============================================================
// RECORDING STATE
// ============================================================

#define RECORD_BITRATE    128
#define RECORD_RING_BYTES (1024 * 1024)
#define RECORD_WORK_BYTES (16 * 1024)

uint8_t* recordRing = nullptr;

volatile size_t recordWritePos = 0;
volatile size_t recordReadPos  = 0;

volatile bool recordingRequested     = false;
volatile bool recordingStopRequested = false;
volatile bool recordingActive        = false;
volatile bool recordingError         = false;

volatile uint32_t recordingDroppedBytes = 0;
volatile uint32_t recordSampleRate      = 48000;
volatile uint8_t recordChannels         = 2;

// Diagnostics: how much PCM the audio hook delivered
volatile uint32_t cbCalls  = 0;
volatile uint32_t cbFrames = 0;

int mixerMusicVolume = 55;
int mixerMicVolume = 70;    // bass blend into the PCM5101 output (audible by default)
uint8_t mixerOutputVolume = 5;
volatile uint8_t mixerMusicVu = 0;
volatile uint8_t mixerOutputVu = 0;
volatile uint8_t stereoLeftVu = 0;
volatile uint8_t stereoRightVu = 0;
volatile uint8_t mixerBassVu = 0;

// ============================================================
// BASS MODULE (PCM1808 ADC, separate from the Navidrome stream)
// ============================================================

#define BASS_I2S_PORT       I2S_NUM_1
#define BASS_SAMPLE_RATE    48000
#define BASS_FFT_SIZE       4096          // FFT window (power of two)
// Frames per I2S read. The ESP32 I2S driver caps a DMA buffer at 1024 BYTES,
// and each stereo 32-bit frame is 8 bytes, so keep this at or below 128 frames.
#define BASS_AUDIO_BUFFER   128

// 20 frames at 48 kHz keeps each capture batch below 1 ms.
#define BASS_LATENCY_FRAMES 20

// The PCM1808 output is a hardware signal, NOT part of the Navidrome stream,
// so it is captured on its own I2S port by a dedicated task. That task
// publishes the effected mono signal into a lock-free ring buffer, which the
// PCM5101 output hook (audio_process_i2s) drains and mixes into the music.

I2SStream  bassI2s;
AudioRealFFT bassFft;

// Mono effected bass handed from bassTask to the PCM5101 mixer.
// Sized for a few tens of milliseconds of 48 kHz audio.
#define BASS_MIX_RING_SAMPLES 4096          // power of two

static int16_t bassMixRing[BASS_MIX_RING_SAMPLES];
static volatile uint32_t bassMixWritePos = 0;   // samples written by bassTask
static volatile uint32_t bassMixReadPos  = 0;   // samples consumed by the hook

// Fractional playhead used when the output rate differs from 48 kHz.
static float bassMixPhase = 1.0f;

// Mix level for the bass in the PCM5101 output path (0..100). Driven by the
// mixer page's BASS IN fader, with a small headroom trim applied in the hook.
#define BASS_MIX_TRIM 1.5f

// When nothing is streaming the decoder does not touch I2S, so a looping
// silent WAV keeps it running and the bass stays mixed in by the output hook.

enum BassEffect : uint8_t
{
    BASS_FX_CLEAN,
    BASS_FX_DRIVE,
    BASS_FX_FUZZ,
    BASS_FX_CHORUS,
    BASS_FX_DELAY,
    BASS_FX_REVERB,
    BASS_FX_COUNT
};

const char* bassEffectNames[BASS_FX_COUNT] =
{
    "CLEAN", "DRIVE", "FUZZ", "CHORUS", "DELAY", "REVERB"
};

// Six effect slot colours (right-hand column of the Bass page)
const uint16_t bassEffectColours[BASS_FX_COUNT] =
{
    0x2E8B, 0xFD20, 0xF800, 0x07FF, 0x781F, 0x07E0
};

volatile uint8_t bassEffect       = BASS_FX_CLEAN;
volatile uint16_t bassTunerHz     = 0;      // detected fundamental in Hz
volatile uint8_t  bassTunerNote   = 0;      // 0..11 (C..B)
volatile uint8_t  bassTunerOctave = 0;
volatile int8_t   bassTunerCents  = 0;      // -50..+50
volatile uint8_t  bassTunerConfidence = 0;  // 0..100
volatile bool      bassTunerReady = false;
volatile bool      bassTunerDirty = false;
volatile bool      bassTunerEnabled = false;

int bassSelectedSlot = 0;

TaskHandle_t bassTaskHandle = nullptr;

// Note names used by the tuner display
const char* bassNoteNames[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

String currentRecordingFilename = "";
File recordingFile;
MP3EncoderShine mp3Encoder;
TaskHandle_t recordingTaskHandle = nullptr;

// Batches Shine's tiny (~417 byte) frames into big SD writes
class BufferedFileOut : public Print
{
public:
    bool begin(File f, size_t size = 16384)
    {
        file = f; cap = size; len = 0;
        buf = (uint8_t*)ps_malloc(size);
        return buf != nullptr;
    }

    size_t write(uint8_t b) override { return write(&b, 1); }

    size_t write(const uint8_t* d, size_t n) override
    {
        size_t left = n;
        while (left)
        {
            size_t c = min(left, cap - len);
            memcpy(buf + len, d, c);
            len += c; d += c; left -= c;
            if (len == cap) flush();
        }
        return n;
    }

    void flush()
    {
        if (len && file) { file.write(buf, len); len = 0; }
    }

    void close()
    {
        flush();
        if (file) { file.flush(); file.close(); }
        if (buf) { free(buf); buf = nullptr; }
    }

private:
    File file;
    uint8_t* buf = nullptr;
    size_t cap = 0, len = 0;
};

BufferedFileOut recOut;

// --------------BUTTONS----------

struct Button { int16_t x, y, w, h; };

Button volumeDownButton = {   0, 155, 50, 45 };
Button prevButton       = {  54, 155, 50, 45 };
Button shuffleButton    = { 108, 155, 50, 45 };
Button playButton       = { 162, 155, 50, 45 };
Button nextButton       = { 216, 155, 50, 45 };
Button volumeUpButton   = { 270, 155, 50, 45 };

bool inButton(const Button& b, int16_t x, int16_t y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

// --------------PROTOTYPES--------------

void drawHeader(const char* title);
void drawHome();
void drawMixer();
void drawMic();
void redrawMixerFader(uint8_t fader);
bool initBassInput();
void setBassEffect(uint8_t effect);
void bassMixPush(const int16_t* samples, size_t count);
int16_t bassMixPull(float step);
void drawBassTuner();
void drawBassEffectButtons();
void drawNavigationButtons();
void drawSD(bool reload = true);
void loadSDFileList();
void playSDFile(int index);
void drawNowPlaying();
void drawNowPlayingControls();
void drawHeaderButtons();
void drawPlaybackProgress();
void drawPlaylists();
void drawArtists();
void drawAlbums();
void drawRecentAlbums();
void drawSongs();
void drawRadioStations();
void drawListArea();
void drawListScrollbar(int itemCount, int offset);
void drawRadioMetadata();
void handleTouch(int16_t x, int16_t y);
void goBack();
void stopPlaybackForLibraryRequest();
void stopRecording();
void reportNavidromePlayback(bool submission);
String getSDDisplayName(const String& path);
void playSong(int index);
void playNextSong();
void playRadioStation(int index);
void setupWebServer();

// ------------RECORD RING BUFFER-------------

size_t recordAvailable()
{
    size_t w = recordWritePos;
    size_t r = recordReadPos;
    return (w >= r) ? (w - r) : (RECORD_RING_BYTES - r + w);
}

bool recordPush(const uint8_t* data, size_t length)
{
    if (!recordRing || length == 0 || length >= RECORD_RING_BYTES) return false;

    size_t w = recordWritePos;
    size_t r = recordReadPos;
    size_t used = (w >= r) ? (w - r) : (RECORD_RING_BYTES - r + w);

    if (length > RECORD_RING_BYTES - used - 1)
    {
        recordingDroppedBytes += length;
        return false;
    }

    size_t first = min(length, (size_t)RECORD_RING_BYTES - w);
    memcpy(recordRing + w, data, first);
    if (length > first) memcpy(recordRing, data + first, length - first);

    __sync_synchronize();
    recordWritePos = (w + length) % RECORD_RING_BYTES;
    return true;
}

size_t recordPop(uint8_t* destination, size_t maximum)
{
    if (!recordRing) return 0;

    size_t w = recordWritePos;
    size_t r = recordReadPos;
    size_t available = (w >= r) ? (w - r) : (RECORD_RING_BYTES - r + w);
    size_t amount = min(available, maximum);

    if (amount > 0)
    {
        size_t first = min(amount, (size_t)RECORD_RING_BYTES - r);
        memcpy(destination, recordRing + r, first);
        if (amount > first) memcpy(destination + first, recordRing, amount - first);

        __sync_synchronize();
        recordReadPos = (r + amount) % RECORD_RING_BYTES;
    }
    return amount;
}

// ----------------RECORDING FILENAME---------

String makeRecordingFilename()
{
    int highestNumber = 0;
    char filename[40];

    for (int number = 1; number <= 9999; number++)
    {
        snprintf(
            filename,
            sizeof(filename),
            "/RECORD_%04d.mp3",
            number
        );

        if (SD.exists(filename))
        {
            highestNumber = number;
        }
    }

    int nextNumber = highestNumber + 1;

    if (nextNumber > 9999)
        return "/RECORD_FULL.mp3";

    snprintf(
        filename,
        sizeof(filename),
        "/RECORD_%04d.mp3",
        nextNumber
    );

    return String(filename);
}


// ----------------RECORDING TASK-------------

void recordingTask(void* parameter)
{
    uint8_t* workBuffer = (uint8_t*)ps_malloc(RECORD_WORK_BYTES);

    if (!workBuffer)
    {
        Serial.println("[REC] Failed to allocate work buffer");
        recordingError = true;
        vTaskDelete(nullptr);
        return;
    }

    uint32_t lastFlush = 0;
    uint32_t writeLogs = 0;

    for (;;)
    {
        // ---------------- START ----------------
        if (recordingRequested && !recordingActive)
        {
            recordingRequested = false;

            if (recordingStopRequested)
            {
                recordingStopRequested = false;
                vTaskDelay(pdMS_TO_TICKS(1));
                continue;
            }

            recordingStopRequested = false;

            if (!sdReady)
            {
                Serial.println("[REC] SD not ready");
                recordingError = true;
            }
            else
            {
                currentRecordingFilename = makeRecordingFilename();
                recordingFile = SD.open(currentRecordingFilename, FILE_WRITE);

                if (!recordingFile)
                {
                    Serial.println("[REC] Could not open recording file");
                    recordingError = true;
                }
                else if (!recOut.begin(recordingFile))
                {
                    Serial.println("[REC] Could not allocate output buffer");
                    recordingFile.close();
                    SD.remove(currentRecordingFilename);
                    recordingError = true;
                }
                else
                {
                    uint32_t sampleRate = recordSampleRate;
                    if (sampleRate < 8000 || sampleRate > 48000) sampleRate = 48000;

                    AudioInfo recordInfo(sampleRate, recordChannels, 16);

                    mp3Encoder.setBitrate(RECORD_BITRATE);
                    mp3Encoder.setAudioInfo(recordInfo);
                    mp3Encoder.setOutput(recOut);

                    if (!mp3Encoder.begin())
                    {
                        Serial.println("[REC] MP3 encoder failed");
                        recOut.close();
                        SD.remove(currentRecordingFilename);
                        recordingError = true;
                    }
                    else
                    {
                        recordingError = false;
                        recordingDroppedBytes = 0;
                        cbCalls = 0;
                        cbFrames = 0;
                        writeLogs = 0;
                        lastFlush = millis();

                        recordingActive = true;

                        Serial.print("[REC] Recording: ");
                        Serial.println(currentRecordingFilename);
                        Serial.printf("[REC] Sample rate: %u Hz, bitrate: %d kbps\n",
                                      (unsigned)sampleRate, RECORD_BITRATE);
                    }
                }
            }
        }

        // ---------------- ENCODE ----------------
        if (recordingActive)
        {
            size_t available = recordAvailable();

            if (available >= 4096)
            {
                size_t amount = recordPop(workBuffer,
                                          min(available, (size_t)RECORD_WORK_BYTES));
                if (amount > 0)
                {
                    size_t written = mp3Encoder.write(workBuffer, amount);

                    if (writeLogs < 3)
                    {
                        Serial.printf("[REC] encoder.write(%u) -> %u\n",
                                      (unsigned)amount, (unsigned)written);
                        writeLogs++;
                    }
                }
            }

            // Periodic flush so an interrupted recording is still usable
            if (millis() - lastFlush > 2000)
            {
                recordingFile.flush();
                lastFlush = millis();
            }
        }

        // ---------------- STOP ----------------
        if (recordingStopRequested && recordingActive)
        {
            recordingStopRequested = false;

            Serial.println("[REC] Flushing recording buffer...");

            while (recordAvailable() > 0)
            {
                size_t amount = recordPop(workBuffer,
                                          min(recordAvailable(), (size_t)RECORD_WORK_BYTES));
                if (amount == 0) break;

                mp3Encoder.write(workBuffer, amount);
                vTaskDelay(pdMS_TO_TICKS(1));
            }

            Serial.println("[REC] Finalising MP3...");
            mp3Encoder.end();

            Serial.printf("[REC] hook calls=%u frames=%u\n",
                          (unsigned)cbCalls, (unsigned)cbFrames);

            recOut.close();

            recordingActive = false;

            Serial.println("[REC] Recording stopped");
            Serial.print("[REC] File: ");
            Serial.println(currentRecordingFilename);
            Serial.print("[REC] Dropped bytes: ");
            Serial.println(recordingDroppedBytes);
        }

        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

// ----------------START / STOP / TOGGLE RECORDING----------------

bool startRecording()
{
    if (!sdReady)
    {
        Serial.println("[REC] SD card unavailable");
        return false;
    }

    if (!recordRing)
    {
        Serial.println("[REC] Recording buffer unavailable");
        return false;
    }

    if (recordingActive) return true;

    if (!audio.isRunning())
    {
        Serial.println("[REC] Nothing is playing");
        return false;
    }

    recordWritePos = 0;
    recordReadPos = 0;

    uint32_t rate = audio.getSampleRate();
    recordSampleRate = (rate >= 8000 && rate <= 48000) ? rate : 48000;

    uint8_t channels = audio.getChannels();
    recordChannels = (channels >= 1 && channels <= 2) ? channels : 2;

    recordingError = false;
    recordingDroppedBytes = 0;
    recordingStopRequested = false;
    recordingRequested = true;

    Serial.printf("[REC] Requested at %u Hz\n", (unsigned)recordSampleRate);
    return true;
}

void stopRecording()
{
    recordingStopRequested = true;
    if (!recordingActive) recordingRequested = false;
}

void toggleRecording()
{
    if (recordingActive || recordingRequested) stopRecording();
    else startRecording();
}

// ----------------WEB UI----------------

const char WEB_UI[] PROGMEM = R"rawliteral(
<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 Navidrome Client</title><style>
:root{color-scheme:dark;font-family:system-ui,sans-serif}body{max-width:760px;margin:0 auto;padding:20px;background:#07151c;color:#eef7f8}h1{font-size:1.35rem;margin:0 0 16px}.panel{background:#102a34;border:1px solid #285362;border-radius:12px;padding:16px;margin:12px 0}.muted{color:#9bb7bd;font-size:.9rem}.title{font-size:1.25rem;margin:7px 0;overflow-wrap:anywhere}.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap}button{border:0;border-radius:8px;background:#087f8c;color:white;padding:11px 14px;font-size:1rem;cursor:pointer}button.secondary{background:#27515d}button.active{background:#b53d45}input[type=range]{accent-color:#25c7c9;width:100%}.seek{display:grid;grid-template-columns:auto 1fr auto;gap:10px;align-items:center}.downloads a{display:block;color:#72e1df;padding:7px 0;text-decoration:none;border-bottom:1px solid #285362}.status{display:inline-block;padding:4px 8px;border-radius:99px;background:#28515b;font-size:.8rem}
</style></head><body><h1>ESP32 Navidrome Client</h1>
<section class="panel"><div class="muted" id="source">Connecting...</div><div class="title" id="title">Loading...</div><div class="muted" id="detail"> </div><div class="row"><span class="status" id="state">READY</span><span class="muted" id="bitrate"></span></div></section>
<section class="panel"><div class="seek"><span id="current">0:00</span><input id="seek" type="range" min="0" max="0" value="0"><span id="duration">0:00</span></div><div class="row" style="margin-top:14px"><button onclick="action('prev')">Prev</button><button onclick="action('playpause')" id="play">Play</button><button onclick="action('next')">Next</button><button onclick="action('shuffle')" class="secondary">Shuffle</button><button onclick="action('record')" class="secondary" id="record">Record</button></div><div class="row" style="margin-top:12px"><span class="muted">Music</span><input id="musicVolume" type="range" min="0" max="100" value="55" onpointerdown="draggingMixer=true" onpointerup="draggingMixer=false" oninput="mixerVolume('music',this.value)"></div><div class="row"><span class="muted">Bass in</span><input id="bassVolume" type="range" min="0" max="100" value="70" onpointerdown="draggingMixer=true" onpointerup="draggingMixer=false" oninput="mixerVolume('bass',this.value)"></div><div class="row"><span class="muted">Bass tuner</span><span id="bassNote" style="font-weight:600">--</span><span class="muted" id="bassHz"></span></div><div class="row" id="bassEffects"></div><div class="row"><span class="muted">Output</span><input id="volume" type="range" min="0" max="21" value="5" onpointerdown="draggingMixer=true" onpointerup="draggingMixer=false" oninput="mixerVolume('output',this.value)"></div><div class="row" style="margin-top:14px"><button onclick="action('home')">Home</button><button onclick="action('back')" class="secondary">Back</button><button onclick="action('nowplaying')">Now Playing</button><button onclick="action('sd')" class="secondary">SD</button><button onclick="action('mixer')">Mixer</button><button onclick="action('mic')" class="secondary">Bass</button></div></section>
<section class="panel"><div><strong>Recorded Tracks</strong></div><div class="downloads" id="downloads"><span class="muted">Loading...</span></div></section>
<script>
const $=id=>document.getElementById(id);let dragging=false,draggingMixer=false,mixerTimers={};
function fmt(s){s=Math.max(0,Math.floor(s||0));return Math.floor(s/60)+':'+String(s%60).padStart(2,'0')}
async function action(name){await fetch('/api/action?action='+encodeURIComponent(name));refresh()}
function mixerVolume(channel,value){clearTimeout(mixerTimers[channel]);mixerTimers[channel]=setTimeout(()=>fetch('/api/action?action=mixer&channel='+channel+'&value='+value),120)}
async function refresh(){try{let r=await fetch('/api/status'),s=await r.json();$('source').textContent=s.screen+' / '+s.source;$('title').textContent=s.title;$('detail').textContent=s.detail;$('state').textContent=s.state;$('bitrate').textContent=s.bitrate?s.bitrate+' kbps':'';$('current').textContent=fmt(s.current);$('duration').textContent=fmt(s.duration);$('play').textContent=s.playing?'Pause':'Play';$('record').classList.toggle('active',s.recording);$('record').textContent=s.recording?'Stop recording':'Record';if(!draggingMixer){$('musicVolume').value=s.musicVolume;$('bassVolume').value=s.bassVolume;$('volume').value=s.outputVolume}$('bassNote').textContent=s.bassNote;$('bassHz').textContent=s.bassHz?s.bassHz+' Hz':'';fxNames.forEach((n,i)=>$('fx'+i).classList.toggle('active',i===s.bassEffect))if(!dragging){$('seek').max=s.duration;$('seek').value=s.current} }catch(e){$('state').textContent='OFFLINE'}}
async function downloads(){let r=await fetch('/api/recordings'),items=await r.json();$('downloads').innerHTML=items.length?items.map(x=>'<a href="/download?name='+encodeURIComponent(x.name)+'">'+x.name+' ('+x.size+' bytes)</a>').join(''):'<span class="muted">No recordings yet</span>'}
const fxNames=['CLEAN','DRIVE','FUZZ','CHORUS','DELAY','REVERB'];const fxColours=['#2e8b57','#ffa500','#e03030','#2577ff','#8b3fbf','#20c060'];
function buildEffects(){$('bassEffects').innerHTML='<span class="muted">FX</span>'+fxNames.map((n,i)=>'<button style="background:'+fxColours[i]+'" onclick="setEffect('+i+')" id="fx'+i+'">'+n+'</button>').join('')}
function setEffect(i){fetch('/api/action?action=mixer&channel=effect&value='+i);refresh()}
$('seek').addEventListener('pointerdown',()=>dragging=true);$('seek').addEventListener('pointerup',()=>{dragging=false;fetch('/api/action?action=seek&value='+$('seek').value);refresh()});buildEffects();setInterval(refresh,1000);setInterval(downloads,5000);refresh();downloads();
</script></body></html>)rawliteral";

String webTitle()
{
    if (nowPlayingIsRadio) return nowPlayingRadioSong.length() ? nowPlayingRadioSong : nowPlayingRadioName;
    if (sdPlaybackActive) return getSDDisplayName(currentSDFilePath);
    if (selectedSong >= 0 && selectedSong < songCount) return songs[selectedSong].title;
    return "Nothing playing";
}

String webDetail()
{
    if (nowPlayingIsRadio) return nowPlayingRadioArtist;
    if (sdPlaybackActive) return currentSDFilePath;
    if (selectedSong >= 0 && selectedSong < songCount)
        return songs[selectedSong].artist + " - " + songs[selectedSong].album;
    return "";
}

void webStatus()
{
    JsonDocument json;
    const char* screenName = "HOME";
    switch (currentScreen)
    {
        case SCREEN_NOW_PLAYING: screenName = "NOW PLAYING"; break;
        case SCREEN_SD:          screenName = "SD"; break;
        case SCREEN_PLAYLISTS:   screenName = "PLAYLISTS"; break;
        case SCREEN_ARTISTS:     screenName = "ARTISTS"; break;
        case SCREEN_ALBUMS:      screenName = "ALBUMS"; break;
        case SCREEN_SONGS:       screenName = "SONGS"; break;
        case SCREEN_RADIO:       screenName = "RADIO"; break;
        case SCREEN_RECENT:      screenName = "RECENT"; break;
        case SCREEN_MIXER:       screenName = "MIXER"; break;
        case SCREEN_MIC:         screenName = "BASS"; break;
        default:                 break;
    }

    json["screen"] = screenName;
    json["source"] = nowPlayingIsRadio
        ? (nowPlayingRadioName.length() ? nowPlayingRadioName : String("Radio"))
        : (sdPlaybackActive ? "SD card" : "Navidrome");
    json["title"] = webTitle();
    json["detail"] = webDetail();
    json["state"] = recordingActive ? "RECORDING" : (audio.isRunning() ? "PLAYING" : (userPaused ? "PAUSED" : "READY"));
    json["playing"] = audio.isRunning();
    json["recording"] = recordingActive || recordingRequested;
    json["musicVolume"] = mixerMusicVolume;
    json["bassVolume"] = mixerMicVolume;
    json["outputVolume"] = mixerOutputVolume;
    json["bassMonitor"] = mixerMicVolume;
    json["bassEffect"] = bassSelectedSlot;
    json["bassNote"] = bassTunerReady
        ? String(bassNoteNames[bassTunerNote]) + String(bassTunerOctave)
        : String("--");
    json["bassHz"] = bassTunerReady ? bassTunerHz : 0;
    json["bassCents"] = bassTunerReady ? bassTunerCents : 0;
    json["current"] = audio.getAudioCurrentTime();
    json["duration"] = audio.getAudioFileDuration();
    json["bitrate"] = nowPlayingBitrate;
    String output;
    serializeJson(json, output);
    webServer.send(200, "application/json", output);
}

void webRecordings()
{
    JsonDocument json;
    JsonArray files = json.to<JsonArray>();

    if (sdReady)
    {
        File root = SD.open("/");
        File file = root ? root.openNextFile() : File();
        while (file)
        {
            String name = String(file.name());
            if (!name.startsWith("/")) name = "/" + name;
            String upper = name;
            upper.toUpperCase();
            bool isCurrentRecording = (recordingActive || recordingRequested) &&
                                      name.equalsIgnoreCase(currentRecordingFilename);

            if (!file.isDirectory() && upper.startsWith("/RECORD_") && upper.endsWith(".MP3") &&
                !isCurrentRecording)
            {
                JsonObject item = files.add<JsonObject>();
                item["name"] = name;
                item["size"] = (uint32_t)file.size();
            }
            file.close();
            file = root.openNextFile();
        }
        root.close();
    }

    String output;
    serializeJson(json, output);
    webServer.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
    webServer.send(200, "application/json", output);
}

void webAction()
{
    String action = webServer.hasArg("action") ? webServer.arg("action") : "";

    if (action == "home")
    {
        drawHome();
    }
    else if (action == "back")
    {
        goBack();
    }
    else if (action == "nowplaying")
    {
        drawNowPlaying();
    }
    else if (action == "sd")
    {
        drawSD();
    }
    else if (action == "mixer" && !webServer.hasArg("channel"))
    {
        drawMixer();
    }
    else if (action == "mic")
    {
        drawMic();
    }
    else if (action == "playpause")
    {
        audio.pauseResume();
        userPaused = !audio.isRunning();
    }
    else if (action == "next")
    {
        if (nowPlayingIsRadio && radioCount > 0) playRadioStation((selectedRadioIndex + 1) % radioCount);
        else playNextSong();
    }
    else if (action == "prev")
    {
        if (nowPlayingIsRadio && radioCount > 0)
        {
            int previous = selectedRadioIndex - 1;
            if (previous < 0) previous = radioCount - 1;
            playRadioStation(previous);
        }
        else if (selectedSong > 0) playSong(selectedSong - 1);
    }
    else if (action == "shuffle") shufflePlayback = !shufflePlayback;
    else if (action == "record") toggleRecording();
    else if (action == "mixer" && webServer.hasArg("channel") && webServer.hasArg("value"))
    {
        String channel = webServer.arg("channel");
        int value = webServer.arg("value").toInt();
        int fader = -1;

        if (channel == "music")
        {
            mixerMusicVolume = constrain(value, 0, 100);
            fader = 0;
        }
        else if (channel == "bass")
        {
            mixerMicVolume = constrain(value, 0, 100);
            fader = 1;
        }
        else if (channel == "effect")
        {
            bassSelectedSlot = constrain(value, 0, BASS_FX_COUNT - 1);
            setBassEffect((uint8_t)bassSelectedSlot);
            fader = -2;   // no mixer redraw needed
        }
        else if (channel == "output")
        {
            mixerOutputVolume = constrain(value, 0, 21);
            fader = 2;
        }

        if (currentScreen == SCREEN_MIXER && fader >= 0)
            redrawMixerFader(fader);
        else if (currentScreen == SCREEN_MIC && fader == -2)
            drawBassEffectButtons();
    }
    else if (action == "volume" && webServer.hasArg("value"))
        mixerOutputVolume = constrain(webServer.arg("value").toInt(), 0, 21);
    else if (action == "seek" && webServer.hasArg("value"))
    {
        uint32_t duration = audio.getAudioFileDuration();
        long requested = webServer.arg("value").toInt();
        uint32_t target = requested > 0 ? (uint32_t)requested : 0;
        if (duration > 0) audio.setAudioPlayPosition((uint16_t)min(target, duration));
    }

    if (currentScreen == SCREEN_NOW_PLAYING)
    {
        drawNowPlayingControls();
        drawHeaderButtons();
    }

    webServer.send(204, "text/plain", "");
}

void webDownload()
{
    if (!sdReady || !webServer.hasArg("name"))
    {
        webServer.send(400, "text/plain", "Missing recording");
        return;
    }

    String name = webServer.arg("name");
    String upper = name;
    upper.toUpperCase();
    if (!name.startsWith("/") || name.indexOf("..") >= 0 ||
        !upper.startsWith("/RECORD_") || !upper.endsWith(".MP3"))
    {
        webServer.send(403, "text/plain", "Invalid recording");
        return;
    }

    File file = SD.open(name, FILE_READ);
    if (!file)
    {
        webServer.send(404, "text/plain", "Recording not found");
        return;
    }

    webServer.sendHeader("Content-Disposition", "attachment; filename=""" + name.substring(1) + """");
    webServer.streamFile(file, "audio/mpeg");
    file.close();
}

void setupWebServer()
{
    webServer.on("/", HTTP_GET, []() { webServer.send(200, "text/html", WEB_UI); });
    webServer.on("/api/status", HTTP_GET, webStatus);
    webServer.on("/api/recordings", HTTP_GET, webRecordings);
    webServer.on("/api/action", HTTP_GET, webAction);
    webServer.on("/download", HTTP_GET, webDownload);
    webServer.onNotFound([]() { webServer.send(404, "text/plain", "Not found"); });
    webServer.begin();
    Serial.print("[WEB] http://");
    Serial.println(WiFi.localIP());
}

// ----------------RAW AUDIO HOOK----------------

void audio_process_i2s(int16_t* outBuff,
                       uint16_t validSamples,
                       uint8_t bitsPerSample,
                       uint8_t channels,
                       bool* continueI2S)
{
    if (continueI2S) *continueI2S = true;

    if (!outBuff || validSamples == 0) return;
    if (bitsPerSample != 16 || channels == 0 || channels > 2) return;

    uint32_t musicPeak = 0;
    uint32_t outputPeak = 0;
    uint32_t leftPeak = 0;
    uint32_t rightPeak = 0;
    const float musicGain = mixerMusicVolume / 100.0f;
    const float outputGain = mixerOutputVolume / 21.0f;

    // Bass live-monitor mix into the PCM5101 path. The PCM1808 captures at
    // 48 kHz while the decoded music may run at 44.1/48 kHz, so step the bass
    // playhead by the rate ratio to keep it in tune.
    const uint32_t outputRate = audio.getSampleRate();
    const float bassStep = (outputRate >= 8000)
        ? (float)BASS_SAMPLE_RATE / (float)outputRate
        : 1.0f;
    const float bassGain = (mixerMicVolume / 100.0f) * BASS_MIX_TRIM;

    // One bass sample per output *frame*: pulled on the first channel and
    // reused for the remaining channels so the mono bass sits centred.
    int32_t frameBass = 0;

    for (uint16_t i = 0; i < validSamples * channels; ++i)
    {
        if (channels == 1 || (i % channels) == 0)
            frameBass = (bassGain > 0.0f)
                ? (int32_t)(bassMixPull(bassStep) * bassGain)
                : 0;

        int32_t inputSample = outBuff[i];
        int32_t musicSample = inputSample * musicGain;
        uint32_t musicLevel = musicSample < 0 ? -musicSample : musicSample;
        if (musicLevel > musicPeak) musicPeak = musicLevel;

        int32_t outputSample = musicSample * outputGain + frameBass;
        if (outputSample > 32767) outputSample = 32767;
        if (outputSample < -32768) outputSample = -32768;
        outBuff[i] = (int16_t)outputSample;

        uint32_t outputLevel = outputSample < 0 ? -outputSample : outputSample;
        if (outputLevel > outputPeak) outputPeak = outputLevel;

        if (channels == 1 || (i % channels) == 0)
        {
            if (musicLevel > leftPeak) leftPeak = musicLevel;
        }
        else if (musicLevel > rightPeak)
        {
            rightPeak = musicLevel;
        }
    }

    uint8_t musicVu = min((uint32_t)100, musicPeak / 327);
    uint8_t outputVu = min((uint32_t)100, outputPeak / 327);
    uint8_t leftVu = min((uint32_t)100, leftPeak / 327);
    uint8_t rightVu = min((uint32_t)100, rightPeak / 327);
    if (musicVu > mixerMusicVu) mixerMusicVu = musicVu;
    if (outputVu > mixerOutputVu) mixerOutputVu = outputVu;
    if (leftVu > stereoLeftVu) stereoLeftVu = leftVu;
    if (rightVu > stereoRightVu) stereoRightVu = rightVu;

    if (!recordingActive) return;

    const float recordGain = 1.10f;
    const int16_t maxSample = 32767;
    const int16_t minSample = -32768;

    for (uint16_t i = 0; i < validSamples * channels; ++i)
    {
        float boosted = (float)outBuff[i] * recordGain;
        if (boosted > maxSample) boosted = maxSample;
        if (boosted < minSample) boosted = minSample;
        outBuff[i] = (int16_t)boosted;
    }

    cbCalls++;
    cbFrames += validSamples;

    recordPush((const uint8_t*)outBuff,
               (size_t)validSamples * channels * sizeof(int16_t));
}

// ============================================================
// BASS MODULE  (PCM1808 ADC -> tuner + independent effects)
// ============================================================

// The PCM1808 puts out 24-bit data in a 32-bit I2S frame (MSB aligned, with
// the top data bit delayed by one BCK after LRCK). We therefore read 32-bit
// words and derive the fundamental from the top 16 bits.

static int16_t bassReadBuf[BASS_AUDIO_BUFFER * 2 * 2];  // stereo, 32-bit words in
static int32_t bassChorusBuffer[1024];   // short slap-back for the chorus effect
static int32_t bassDelayBuffer[9600];    // ~200 ms at 48 kHz
static int    bassChorusPos = 0;
static int    bassDelayPos  = 0;

// Detected note-to-frequency table (equal temperament, A4 = 440 Hz).
// Build at runtime instead of storing 88 magic numbers.
float bassNoteFrequency(uint8_t semitone, uint8_t octave)
{
    // MIDI note number: C-1 is 0, so C4 (middle C) = 60
    int midi = (int)(octave + 1) * 12 + semitone;
    return 440.0f * powf(2.0f, (midi - 69) / 12.0f);
}

// Start the PCM1808 capture on I2S port 1, entirely separate from the
// ESP32-audioI2S decoder that streams Navidrome/SD/radio audio on port 0.
bool initBassInput()
{
    I2SConfig cfg = bassI2s.defaultConfig(RX_MODE);
    cfg.port_no        = BASS_I2S_PORT;
    cfg.is_master      = true;
    cfg.sample_rate    = BASS_SAMPLE_RATE;
    cfg.channels       = 2;
    cfg.bits_per_sample = 32;      // PCM1808 frame is 32-bit wide
    cfg.pin_bck        = BASS_I2S_BCLK;
    cfg.pin_ws         = BASS_I2S_LRC;
    cfg.pin_data       = BASS_I2S_DIN;
    // The PCM1808 needs a system clock (MCLK, 256*fs = 12.288 MHz at 48 kHz).
    // Drive it on the SCK pin we wired to GPIO21 and use the APLL so the
    // master clock is exact and inaudibly jittered.
    cfg.pin_mck        = BASS_I2S_SCK;
    cfg.use_apll       = true;
    cfg.fixed_mclk     = BASS_SAMPLE_RATE * 256;   // 12.288 MHz
    // Three small DMA buffers provide a short scheduling cushion.
    cfg.buffer_count   = 3;
    cfg.buffer_size    = BASS_LATENCY_FRAMES * 2 * sizeof(int32_t);   // 256 bytes

    if (!bassI2s.begin(cfg))
    {
        // Do NOT continue on failure: the driver is left uninitialised and
        // any later use would fault, which would crash setup() and boot-loop.
        Serial.println("[BASS] PCM1808 I2S init FAILED - bass input disabled");
        return false;
    }

    // Feed the FFT mono 16-bit frames at BASS_FFT_SIZE length.
    // This allocates the FFT windows, so bail out cleanly if it fails and
    // release the I2S driver rather than leaving a half-built module.
    AudioFFTConfig fftCfg = bassFft.defaultConfig();
    fftCfg.sample_rate     = BASS_SAMPLE_RATE;
    fftCfg.channels        = 1;
    fftCfg.bits_per_sample = 16;
    fftCfg.length          = BASS_FFT_SIZE;
    fftCfg.stride          = BASS_FFT_SIZE;
    fftCfg.channel_used    = 0;

    if (!bassFft.begin(fftCfg) || !bassFft)
    {
        Serial.println("[BASS] FFT init FAILED - bass input disabled");
        bassI2s.end();
        return false;
    }

    Serial.printf("[BASS] PCM1808 I2S ready (SCK=%d BCK=%d LRC=%d DIN=%d @ %d Hz)\n",
                  BASS_I2S_SCK, BASS_I2S_BCLK, BASS_I2S_LRC, BASS_I2S_DIN,
                  BASS_SAMPLE_RATE);
    return true;
}

// --- very light, allocation-free effect stages -----------------------------
// These run only on the captured bass signal, so they never touch the
// Navidrome playback path or its I2S output stream.

static inline int32_t bassEffectsSample(int32_t in, uint8_t fx)
{
    switch (fx)
    {
        case BASS_FX_DRIVE:
        {
            int32_t x = in * 3;
            if (x > 32767) x = 32767;
            if (x < -32768) x = -32768;
            return x;
        }

        case BASS_FX_FUZZ:
        {
            int32_t x = in * 6;
            if (x > 32767) x = 24000;
            if (x < -32768) x = -24000;
            return x;
        }

        case BASS_FX_CHORUS:
        {
            bassChorusBuffer[bassChorusPos] = in;
            bassChorusPos = (bassChorusPos + 1) & 1023;
            // ~12 ms mod delay mixed back in for a chorus tail
            int read = (bassChorusPos + 600) & 1023;
            return in + (bassChorusBuffer[read] >> 1);
        }

        case BASS_FX_DELAY:
        {
            int32_t delayed = bassDelayBuffer[bassDelayPos];
            bassDelayBuffer[bassDelayPos] = in + (delayed >> 2);
            bassDelayPos = (bassDelayPos + 1) % 9600;
            return in + (delayed >> 1);
        }


        case BASS_FX_REVERB:
        {
            // crude single-tap comb reverb
            int read = (bassDelayPos + 2400) % 9600;
            int32_t tail = bassDelayBuffer[read];
            bassDelayBuffer[bassDelayPos] = in + (tail >> 2);
            bassDelayPos = (bassDelayPos + 1) % 9600;
            return in + (tail >> 2);
        }

        case BASS_FX_CLEAN:
        default:
            return in;
    }
}

// --- bass -> PCM5101 mix buffer --------------------------------------------
// Single-producer (bassTask) / single-consumer (audio_process_i2s) lock-free
// ring. bassTask pushes the effected mono signal; the output hook pulls it and
// blends it into the music. Distinct from the recording ring above, which
// captures the *player* output rather than the mic/line input.

void bassMixPush(const int16_t* samples, size_t count)
{
    uint32_t w = bassMixWritePos;
    uint32_t r = bassMixReadPos;
    uint32_t used = (w - r) & (BASS_MIX_RING_SAMPLES - 1);
    uint32_t freeSpace = BASS_MIX_RING_SAMPLES - 1 - used;

    // If the consumer has stalled, drop the oldest samples rather than
    // overwrite audio the output is about to read.
    if (count > freeSpace)
    {
        uint32_t drop = count - freeSpace;
        bassMixReadPos = (r + drop) & (BASS_MIX_RING_SAMPLES - 1);
    }

    for (size_t i = 0; i < count; i++)
    {
        bassMixRing[w] = samples[i];
        w = (w + 1) & (BASS_MIX_RING_SAMPLES - 1);
    }

    __sync_synchronize();
    bassMixWritePos = w;
}

// Pull one sample, advancing the fractional playhead by `step`. `step` is the
// ratio between the bass capture rate (48 kHz) and the current output rate, so
// the bass stays in tune when the music stream runs at 44.1 kHz. Returns 0
// when the ring is empty, which simply mutes the bass for that frame.
int16_t bassMixPull(float step)
{
    uint32_t r = bassMixReadPos;
    uint32_t w = bassMixWritePos;

    if (r == w) return 0;   // underrun: no bass samples available

    // Linear interpolation between the current and next sample removes the
    // zipper noise of plain sample dropping when the rates differ.
    uint32_t rNext = (r + 1) & (BASS_MIX_RING_SAMPLES - 1);
    int16_t a = bassMixRing[r];
    int16_t b = (rNext == w) ? a : bassMixRing[rNext];
    float frac = bassMixPhase;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    int32_t sample = (int32_t)(a + ((int32_t)(b - a) * frac));

    // Advance the playhead; skip (or hold) whole samples when resampling.
    bassMixPhase += step;
    while (bassMixPhase >= 1.0f)
    {
        bassMixPhase -= 1.0f;
        r = (r + 1) & (BASS_MIX_RING_SAMPLES - 1);
        if (r == w) { bassMixPhase = 0.0f; break; }
    }

    __sync_synchronize();
    bassMixReadPos = r;
    return (int16_t)sample;
}

// --- pitch tracking ---------------------------------------------------------
// Uses the FFT peak in the bass/guitar range and refines it with a parabolic
// interpolation across the neighbouring bins, then reports the nearest note
// plus a cents offset so the needle shows how far off the player is.
static void bassTunerUpdate()
{
    const int fftLength = bassFft.length();
    const float binHz = (float)BASS_SAMPLE_RATE / (float)fftLength;

    // Bass guitar fundamentals live in roughly 30 Hz - 1000 Hz
    const int minBin = max(1, (int)(30.0f / binHz));
    const int maxBin = min(fftLength / 2 - 2, (int)(1000.0f / binHz));

    float bestMagnitude = 0.0f;
    int   bestBin = 0;

    for (int b = minBin; b <= maxBin; b++)
    {
        float mag = bassFft.magnitude(b);
        if (mag > bestMagnitude)
        {
            bestMagnitude = mag;
            bestBin = b;
        }
    }

    if (bestBin <= 0 || bestMagnitude < 2.0f)
    {
        bassTunerConfidence = 0;
        bassTunerReady = false;
        bassTunerDirty = true;
        return;
    }

    // Parabolic interpolation around the peak for sub-bin accuracy
    float left  = bassFft.magnitude(bestBin - 1);
    float right = bassFft.magnitude(bestBin + 1);
    float denom = (left - 2.0f * bestMagnitude + right);
    float offset = denom != 0.0f ? 0.5f * (left - right) / denom : 0.0f;
    if (offset > 0.5f)  offset = 0.5f;
    if (offset < -0.5f) offset = -0.5f;

    float peakHz = (bestBin + offset) * binHz;
    if (peakHz < 20.0f || peakHz > 1200.0f)
    {
        bassTunerConfidence = 0;
        bassTunerReady = false;
        bassTunerDirty = true;
        return;
    }

    // Nearest equal-tempered note
    float midiNote = 69.0f + 12.0f * log2f(peakHz / 440.0f);
    int   nearestNote = (int)lroundf(midiNote);
    if (nearestNote < 0) nearestNote = 0;

    int semitone = ((nearestNote % 12) + 12) % 12;
    int octave   = (nearestNote / 12) - 1;
    float noteHz = bassNoteFrequency(semitone, octave);
    float cents  = 1200.0f * log2f(peakHz / noteHz);

    bassTunerHz       = (uint16_t)lroundf(peakHz);
    bassTunerNote     = (uint8_t)semitone;
    bassTunerOctave   = (uint8_t)constrain(octave, 0, 8);
    bassTunerCents    = (int8_t)constrain((int)lroundf(cents), -50, 50);
    bassTunerConfidence = (uint8_t)min(100.0f, bestMagnitude / 50.0f);
    bassTunerReady    = true;
    bassTunerDirty    = true;
}

// Dedicated capture + analysis task for the PCM1808. Kept separate from the
// Navidrome decoder so audio from the bass input is never mixed into the
// music stream and can be tuned/effected on its own.
//
// The 32-bit I2S frames carry 24-bit PCM1808 data. We take the top 16 bits of
// the left channel, run it through the selected effect, then hand a mono
// 16-bit frame to the FFT. The FFT performs the transform itself whenever its
// internal window (BASS_FFT_SIZE samples) fills up.
void bassTask(void* parameter)
{
    const int bytesPerFrame = 2 * sizeof(int32_t);   // stereo, 32-bit slots
    const int readBytes     = BASS_LATENCY_FRAMES * bytesPerFrame;
    int16_t fftFrame[2];                              // mono sample prepended to 0
    int16_t mono[BASS_LATENCY_FRAMES];                // batch for the mix ring

    while (true)
    {
        // Read a small block so the round-trip delay stays short (a few ms).
        int bytes = bassI2s.readBytes((uint8_t*)bassReadBuf, readBytes);

        if (bytes <= 0)
        {
            vTaskDelay(1);            // 1 tick, not 2 ms, keeps latency down
            continue;
        }

        int frames = bytes / bytesPerFrame;
        int32_t* words = (int32_t*)bassReadBuf;

        uint32_t peak = 0;
        int64_t  sumSquares = 0;
        const uint8_t fx = bassEffect;

        for (int f = 0; f < frames; f++)
        {
            // Left channel first from the PCM1808 in I2S/Philips mode.
            // The PCM1808 sends 24-bit data MSB-aligned in a 32-bit slot, so
            // we take the top 16 bits of the left word. (w1 carries the low
            // bits of the same sample plus the right channel and is unused.)
            int32_t raw = words[f * 2] >> 16;
            int32_t s = bassEffectsSample(raw, fx);

            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;

            int32_t level = s < 0 ? -s : s;
            if ((uint32_t)level > peak) peak = (uint32_t)level;
            sumSquares += (int64_t)s * s;

            mono[f] = (int16_t)s;

            if (bassTunerEnabled)
            {
                // The FFT expects interleaved frames for cfg.channels (1).
                fftFrame[0] = (int16_t)s;
                bassFft.write((uint8_t*)fftFrame, sizeof(int16_t));
            }
        }

        // Hand the whole effected block to the PCM5101 mixer in one go.
        bassMixPush(mono, frames);

        // Input level meter (taken before the effect, so it always reads input)
        mixerBassVu = min((uint32_t)100, peak / 327);

        if (!bassTunerEnabled)
        {
            bassTunerReady = false;
            bassTunerConfidence = 0;
        }
        // Silence -> clear the tuner so the needle falls back to centre
        else if (sumSquares <= 1000 * frames / 4)
        {
            bassTunerReady = false;
            bassTunerConfidence = 0;
            bassTunerDirty = true;
        }
        else
        {
            bassTunerUpdate();
        }

    }
}

void setBassEffect(uint8_t effect)
{
    if (effect >= BASS_FX_COUNT) return;
    bassEffect = effect;

    Serial.printf("[BASS] Effect: %s\n", bassEffectNames[effect]);
}

// ----------------SD----------------

bool initSD()
{
    Serial.println();
    Serial.println("[SD] Initialising SD card...");

    pinMode(SD_CS, OUTPUT);
    digitalWrite(SD_CS, HIGH);

    if (!SD.begin(SD_CS, SPI, SD_SPI_SPEED))
    {
        Serial.println("[SD] Mount FAILED");
        sdReady = false;
        return false;
    }

    if (SD.cardType() == CARD_NONE)
    {
        Serial.println("[SD] No card detected");
        sdReady = false;
        return false;
    }

    Serial.print("[SD] Card size: ");
    Serial.print((uint64_t)(SD.cardSize() / (1024ULL * 1024ULL)));
    Serial.println(" MB");

    sdReady = true;
    loadSDFileList();
    return true;
}

bool isSupportedAudioFile(const String& filename)
{
    String lower = filename;
    lower.toLowerCase();

    return lower.endsWith(".mp3") || lower.endsWith(".wav") || lower.endsWith(".aac") ||
           lower.endsWith(".m4a") || lower.endsWith(".flac") || lower.endsWith(".ogg");
}

void loadSDFileList()
{
    sdFileCount = 0;
    if (!sdReady) return;

    File root = SD.open("/");
    if (!root)
    {
        Serial.println("[SD] Cannot open root");
        return;
    }

    File file = root.openNextFile();

    while (file && sdFileCount < MAX_SD_FILES)
    {
        if (!file.isDirectory())
        {
            String name = String(file.name());
            if (!name.startsWith("/")) name = "/" + name;

            bool inProgress = recordingActive &&
                              name.equalsIgnoreCase(currentRecordingFilename);

            if (!inProgress && isSupportedAudioFile(name))
            {
                sdFiles[sdFileCount] = name;
                sdFileCount++;
            }
        }

        file.close();
        file = root.openNextFile();
    }

    root.close();

    sdOffset = min(sdOffset, max(0, sdFileCount - 5));

    Serial.print("[SD] Audio files: ");
    Serial.println(sdFileCount);
}

String getSDDisplayName(const String& path)
{
    String name = path;
    int slash = name.lastIndexOf('/');
    if (slash >= 0) name = name.substring(slash + 1);

    const int maxChars = 34;
    if ((int)name.length() > maxChars)
    {
        name = name.substring(0, maxChars - 3);
        name += "...";
    }
    return name;
}

void drawSDDialog()
{
    tft.fillRect(0, 38, SCREEN_W, 177, ILI9341_BLACK);
    tft.fillRoundRect(25, 62, 270, 120, 10, UI_PANEL);
    tft.drawRoundRect(25, 62, 270, 120, 10, ILI9341_WHITE);

    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);

    if (sdDialog == SD_DIALOG_CONFIRM_DELETE)
    {
        tft.setCursor(52, 72);
        tft.print("DELETE FILE?");

        tft.setTextSize(1);
        String name = getSDDisplayName(sdDialogFilename);
        int16_t width = name.length() * 6;
        if (width > 240) width = 240;
        tft.setCursor(max(35, (SCREEN_W - width) / 2), 108);
        tft.print(name);

        tft.fillRoundRect(42, 137, 95, 30, 6, ILI9341_DARKGREY);
        tft.fillRoundRect(183, 137, 95, 30, 6, ILI9341_RED);

        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(73, 149);
        tft.print("CANCEL");
        tft.setCursor(213, 149);
        tft.print("DELETE");
    }
    else if (sdDialog == SD_DIALOG_PLAYING)
    {
        tft.setCursor(65, 72);
        tft.print("FILE PLAYING");

        tft.setTextColor(ILI9341_YELLOW);
        tft.setTextSize(1);
        tft.setCursor(45, 108);
        tft.print("Stop playback before deleting.");

        tft.fillRoundRect(112, 137, 95, 30, 6, UI_ACCENT);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(146, 149);
        tft.print("OK");
    }
    else if (sdDialog == SD_DIALOG_ERROR)
    {
        tft.setCursor(90, 72);
        tft.print("DELETE FAILED");

        tft.setTextColor(ILI9341_YELLOW);
        tft.setTextSize(1);
        tft.setCursor(55, 108);
        tft.print("The file could not be removed.");

        tft.fillRoundRect(112, 137, 95, 30, 6, ILI9341_RED);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(146, 149);
        tft.print("OK");
    }
}

void requestDeleteSDFile(int index)
{
    if (index < 0 || index >= sdFileCount) return;

    String path = sdFiles[index];

    sdDeleteIndex = index;
    sdDialogFilename = path;

    if (sdPlaybackActive && path.equalsIgnoreCase(currentSDFilePath))
        sdDialog = SD_DIALOG_PLAYING;
    else
        sdDialog = SD_DIALOG_CONFIRM_DELETE;

    drawSDDialog();
}

void confirmDeleteSDFile()
{
    if (sdDeleteIndex < 0 || sdDeleteIndex >= sdFileCount)
    {
        sdDialog = SD_DIALOG_ERROR;
        sdDialogFilename = "Invalid file";
        drawSDDialog();
        return;
    }

    String path = sdFiles[sdDeleteIndex];
    if (!path.startsWith("/")) path = "/" + path;

    if (sdPlaybackActive && path.equalsIgnoreCase(currentSDFilePath))
    {
        sdDialog = SD_DIALOG_PLAYING;
        sdDialogFilename = path;
        drawSDDialog();
        return;
    }

    if (!sdReady)
    {
        sdDialog = SD_DIALOG_ERROR;
        sdDialogFilename = "SD card unavailable";
        drawSDDialog();
        return;
    }

    if (!SD.remove(path.c_str()))
    {
        sdDialog = SD_DIALOG_ERROR;
        sdDialogFilename = "Delete failed";
        Serial.print("SD DELETE FAILED: ");
        Serial.println(path);
        drawSDDialog();
        return;
    }

    Serial.print("SD DELETE OK: ");
    Serial.println(path);

    sdDeleteIndex = -1;
    sdDialogFilename = "";

    loadSDFileList();
    drawSD(false);
}

void cancelSDDelete()
{
    sdDialog = SD_DIALOG_NONE;
    sdDeleteIndex = -1;
    sdDialogFilename = "";
    drawSD(false);
}

// reload=false avoids rescanning the card (used when scrolling)
void drawSD(bool reload)
{
    currentScreen = SCREEN_SD;
    sdDialog = SD_DIALOG_NONE;

    if (reload) loadSDFileList();

    tft.fillScreen(UI_BACKGROUND);
    drawHeader("SD CARD");

    const int visibleItems = 5;

    for (int row = 0; row < visibleItems; row++)
    {
        int index = sdOffset + row;
        int y = 43 + row * 33;

        if (index >= sdFileCount) continue;

        tft.fillRoundRect(5, y, 298, 29, 5, UI_PANEL);
        tft.drawRoundRect(5, y, 298, 29, 5, UI_PANEL_EDGE);

        tft.setTextColor(ILI9341_WHITE);
        tft.setTextSize(1);
        tft.setCursor(12, y + 10);
        tft.print(getSDDisplayName(sdFiles[index]));

        tft.fillRoundRect(237, y + 3, 62, 23, 5, ILI9341_RED);
        tft.drawRoundRect(237, y + 3, 62, 23, 5, ILI9341_WHITE);
        tft.setCursor(253, y + 11);
        tft.print("DEL");
    }

    drawListScrollbar(sdFileCount, sdOffset);
    drawNavigationButtons();
}

void playSDFile(int index)
{
    if (index < 0 || index >= sdFileCount) return;

    if (recordingActive) stopRecording();

    previousScreen = SCREEN_SD;

    nowPlayingIsRadio = false;
    selectedSong = -1;
    songHasStarted = false;
    userPaused = false;
    autoAdvanceHandled = false;

    currentSDFilePath = sdFiles[index];
    sdPlaybackActive = true;

    Serial.println();
    Serial.println("[SD] Playing:");
    Serial.println(currentSDFilePath);

    audio.stopSong();

    bool connected = audio.connecttoFS(SD, currentSDFilePath.c_str());

    Serial.print("[SD] Playback: ");
    Serial.println(connected ? "OK" : "FAILED");

    if (!connected)
    {
        sdPlaybackActive = false;
        currentSDFilePath = "";
    }

    drawNowPlaying();
}

// ----------------HEADER----------------

void drawHeaderButtons()
{
    // SD
    tft.fillRoundRect(3, 3, 42, 30, 6, UI_ACCENT);
    tft.drawRoundRect(3, 3, 42, 30, 6, ILI9341_WHITE);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(12, 14);
    tft.print("SD");

    // RECORD
    uint16_t recordColor = recordingActive ? ILI9341_RED : ILI9341_DARKGREY;

    tft.fillRoundRect(275, 3, 42, 30, 6, recordColor);
    tft.drawRoundRect(275, 3, 42, 30, 6, ILI9341_WHITE);
    tft.fillCircle(296, 18, 7, ILI9341_RED);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(294, 15);
    tft.print("R");
    if (recordingActive)
        tft.fillCircle(296, 18, 4, ILI9341_RED);
        tft.setTextColor(ILI9341_WHITE);
        tft.setTextSize(1);
        tft.setCursor(294, 15);
        tft.print("R");
}

void drawHeader(const char* title)
{
    tft.fillRect(0, 0, SCREEN_W, 38, UI_HEADER);

    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);

    int16_t textWidth = strlen(title) * 12;
    tft.setCursor(max(8, (SCREEN_W - textWidth) / 2), 10);
    tft.print(title);

    if (currentScreen == SCREEN_HOME || currentScreen == SCREEN_MIXER || currentScreen == SCREEN_MIC)
        drawHeaderButtons();
}

// ----------------HOME ICONS (32 x 32)----------------

const uint8_t iconArtist[] PROGMEM = {
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x18, 0xC0, 0x00, 0x00, 0x24, 0x20, 0x00, 0x00, 0x5F, 0xD0, 0x00, 0x00, 0xBF, 0xE8, 0x00,
  0x00, 0xFF, 0xF8, 0x00, 0x03, 0xFF, 0xFE, 0x00, 0x03, 0xFA, 0xFE, 0x40, 0x07, 0xF4, 0x7F, 0x60,
  0x07, 0xE0, 0x3F, 0x70, 0x07, 0xBF, 0xEF, 0x78, 0x03, 0xBF, 0xFE, 0x68, 0x03, 0xDD, 0xD6, 0x68,
  0x00, 0x60, 0x30, 0x68, 0x00, 0x20, 0x21, 0xE0, 0x00, 0x30, 0x23, 0xC0, 0x00, 0x10, 0x41, 0xC0,
  0x00, 0x0C, 0xC0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x60, 0x00,
  0x01, 0xF8, 0xFC, 0x00, 0x03, 0xF8, 0xFE, 0x00, 0x07, 0xFF, 0xFF, 0x00, 0x07, 0xFF, 0xFF, 0x80,
  0x0F, 0xFF, 0xFF, 0x80, 0x0F, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

const uint8_t iconPlaylist[] PROGMEM = {
0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x3F,0xFF,0xFF,0xFC,
0x3F,0xFF,0xFF,0xFC,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
0x3F,0xFF,0xFF,0xFC,0x3F,0xFF,0xFF,0xFC,0x00,0x00,0x00,0x00,
0x00,0x00,0x03,0xC0,0x00,0x00,0x03,0xC0,0x00,0x00,0x03,0x60,
0x00,0x00,0x03,0x60,0x3F,0xFF,0x03,0x30,0x3F,0xFF,0x03,0x30,
0x00,0x00,0x03,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x3B,0x00,
0x00,0x00,0x7F,0x00,0x00,0x00,0xFF,0x00,0x00,0x00,0xFF,0x00,
0x00,0x00,0x7C,0x00,0x00,0x00,0x38,0x00,0x00,0x00,0x00,0x00,
0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
};

const uint8_t iconRadio[] PROGMEM = {
0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x06,0x00,0x00,0x00,0x0C,0x00,0x00,0x00,0x18,0x00,
0x00,0x00,0x30,0x00,0x00,0x00,0x7F,0xF8,0x00,0x00,0xDF,0xF8,0x00,0x01,0x90,0x08,0x00,0x03,0x10,
0x08,0x00,0x1F,0xFF,0xFF,0xF8,0x10,0x00,0x00,0x08,0x10,0x78,0x00,0x08,0x11,0x86,0x1F,0xE8,0x12,
0x01,0x10,0x28,0x14,0x00,0x90,0x28,0x18,0x00,0x50,0x28,0x18,0x00,0x5F,0xE8,0x18,0x30,0x40,0x08,
0x18,0x30,0x47,0x88,0x18,0x30,0x48,0x48,0x18,0x00,0x50,0x28,0x18,0x00,0x50,0x28,0x14,0x00,0x90,
0x28,0x12,0x01,0x10,0x28,0x11,0x86,0x10,0x28,0x10,0x78,0x08,0x48,0x10,0x00,0x07,0x88,0x1F,0xFF,
0xFF,0xF8,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
};

const uint8_t iconLatest[] PROGMEM = {
0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x1F,0xF8,0x00,0x00,0x61,0x86,
0x00,0x00,0x81,0x81,0x00,0x03,0x01,0x80,0xC0,0x02,0x00,0x00,0x40,0x04,0x01,0x80,0x20,0x08,0x01,
0x80,0x10,0x08,0x01,0x80,0x10,0x10,0x01,0x80,0x08,0x10,0x01,0x80,0x08,0x10,0x01,0x80,0x08,0x10,
0x01,0x80,0x08,0x1E,0x01,0xFE,0x78,0x1E,0x00,0xFE,0x78,0x10,0x00,0x00,0x08,0x10,0x00,0x00,0x08,
0x10,0x00,0x00,0x08,0x10,0x00,0x00,0x08,0x08,0x00,0x00,0x10,0x08,0x00,0x00,0x10,0x04,0x00,0x00,
0x30,0x02,0x00,0x00,0x70,0x03,0x01,0x80,0xF0,0x00,0x81,0x81,0xF8,0x00,0x61,0x86,0xF8,0x00,0x1F,
0xF8,0x30,0x00,0x00,0x00,0x30,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
};

const uint8_t iconMixer[] PROGMEM = {
0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7F,0xFF,0xFF,0xFE,
0x40,0x00,0x00,0x02,0x40,0x00,0x00,0x02,0x40,0x00,0x00,0x02,
0x42,0x08,0x10,0x42,0x42,0x08,0x10,0x42,0x4F,0x88,0x10,0x42,
0x4D,0x88,0x10,0x42,0x4D,0x88,0x10,0x42,0x4F,0x88,0x10,0x42,
0x42,0x08,0x7C,0x42,0x42,0x08,0x6C,0x42,0x42,0x08,0x6C,0x42,
0x42,0x08,0x7C,0x42,0x42,0x08,0x10,0x42,0x42,0x3E,0x10,0x42,
0x42,0x36,0x10,0x42,0x42,0x36,0x10,0x42,0x42,0x3E,0x11,0xF2,
0x42,0x08,0x11,0xB2,0x42,0x08,0x11,0xB2,0x42,0x08,0x11,0xF2,
0x42,0x08,0x10,0x42,0x42,0x08,0x10,0x42,0x40,0x00,0x00,0x02,
0x40,0x00,0x00,0x02,0x40,0x00,0x00,0x02,0x7F,0xFF,0xFF,0xFE,
0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
};
const uint8_t iconMic[] PROGMEM = {
0x00,0x00,0x00,0x0F,0x00,0x00,0x00,0x1F,0x00,0x00,0x00,0x3F,
0x00,0x00,0x00,0x3E,0x00,0x00,0x00,0x3C,0x00,0x00,0x00,0x30,
0x00,0x00,0x00,0x60,0x00,0x00,0x00,0xC0,0x00,0x00,0x01,0x80,
0x00,0x00,0x03,0x00,0x00,0x00,0x06,0x00,0x00,0x00,0x0C,0x00,
0x00,0x07,0xF8,0x00,0x00,0x08,0x30,0x00,0x00,0x10,0x68,0x00,
0x03,0xE0,0xC8,0x00,0x04,0x01,0x88,0x00,0x08,0x02,0x08,0x00,
0x10,0x04,0x08,0x00,0x20,0x38,0x08,0x00,0x20,0x78,0x10,0x00,
0x20,0xFC,0x20,0x00,0x20,0xFC,0x40,0x00,0x20,0xF8,0x40,0x00,
0x21,0x30,0x40,0x00,0x22,0x00,0x40,0x00,0x24,0x00,0x40,0x00,
0x10,0x00,0x80,0x00,0x08,0x01,0x00,0x00,0x04,0x02,0x00,0x00,
0x03,0xFC,0x00,0x00,0x00,0x00,0x00,0x00
};

// ------------------------HOME-------------------------

void drawHome()
{
    currentScreen = SCREEN_HOME;

    tft.fillScreen(UI_BACKGROUND);
    drawHeader("NAVIDROME");

    const char* labels[] = { "ARTIST", "PLAYLIST", "RADIO", "LATEST", "MIXER", "BASS" };
    const uint16_t colors[] = { 0x149F, 0x13A6, 0x025B, 0x72A0, 0xC2A0, 0xA145 };
    const uint8_t* icons[] = { iconArtist, iconPlaylist, iconRadio, iconLatest, iconMixer, iconMic };

    for (uint8_t index = 0; index < 6; index++)
    {
        int16_t row = index / 2;
        int16_t column = index % 2;
        int16_t x = 5 + column * 160;
        int16_t y = 43 + row * 53;

        tft.fillRoundRect(x, y, 150, 45, 8, colors[index]);
        tft.drawRoundRect(x, y, 150, 45, 8, UI_PANEL_EDGE);
        if (icons[index] != nullptr)
            tft.drawBitmap(x + 8, y + 7, icons[index], 32, 32, ILI9341_WHITE);

        tft.setTextColor(ILI9341_WHITE);
        tft.setTextSize(2);
        int16_t textWidth = strlen(labels[index]) * 6 * 2;
        tft.setCursor(x + (icons[index] == nullptr ? (150 - textWidth) / 2 : 48), y + 15);
        tft.print(labels[index]);
    }

    drawNavigationButtons();
}

void drawMixerSlider(const char* label, int value, int16_t y)
{
    const int16_t trackX = 14;
    const int16_t trackWidth = 292;
    const int16_t railX = 18;
    const int16_t railWidth = 284;
    int boundedValue = constrain(value, 0, 100);
    int16_t knobX = railX + railWidth * boundedValue / 100;

    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(14, y - 15);
    tft.print(label);
    tft.fillRect(284, y - 16, 28, 10, UI_BACKGROUND);
    tft.setCursor(284, y - 15);
    tft.print(boundedValue);

    tft.fillRect(trackX - 8, y - 1, trackWidth + 16, 18, UI_BACKGROUND);
    tft.fillRoundRect(trackX, y, trackWidth, 16, 5, UI_PANEL);
    tft.drawRoundRect(trackX, y, trackWidth, 16, 5, UI_PANEL_EDGE);
    if (knobX > railX)
        tft.fillRect(railX, y + 5, knobX - railX, 6, UI_ACCENT);
    tft.fillCircle(knobX, y + 8, 7, ILI9341_WHITE);
}

void drawMixerMeter(const char* label, uint8_t value, int16_t y)
{
    tft.setTextColor(UI_MUTED);
    tft.setTextSize(1);
    tft.setCursor(14, y - 1);
    tft.print(label);

    tft.fillRoundRect(48, y, 258, 8, 3, UI_PANEL);
    tft.drawRoundRect(48, y, 258, 8, 3, UI_PANEL_EDGE);
    int16_t width = 254 * value / 100;
    if (width > 0)
    {
        int greenWidth = width < 190 ? width : 190;
        int remainingWidth = width - greenWidth;
        int yellowWidth = remainingWidth < 38 ? remainingWidth : 38;
        int redWidth = remainingWidth - yellowWidth;
        if (greenWidth > 0) tft.fillRect(50, y + 2, greenWidth, 4, ILI9341_GREEN);
        if (yellowWidth > 0) tft.fillRect(50 + greenWidth, y + 2, yellowWidth, 4, ILI9341_YELLOW);
        if (redWidth > 0) tft.fillRect(50 + greenWidth + yellowWidth, y + 2, redWidth, 4, ILI9341_RED);
    }
    tft.drawFastVLine(50 + 254 * 75 / 100, y + 1, 6, UI_MUTED);
    tft.drawFastVLine(50 + 254 * 90 / 100, y + 1, 6, UI_MUTED);
}

void redrawMixerFader(uint8_t fader)
{
    if (fader == 0)
    {
        drawMixerSlider("MUSIC", mixerMusicVolume, 66);
        drawMixerMeter("VU", mixerMusicVu, 86);
    }
    else if (fader == 1)
    {
        // Fader sets how much of the effected bass input is mixed into the
        // PCM5101 output alongside the music.
        drawMixerSlider("BASS IN", mixerMicVolume, 116);
        drawMixerMeter("VU", mixerBassVu, 136);
    }
    else
    {
        drawMixerSlider("OUTPUT", mixerOutputVolume * 100 / 21, 166);
        drawMixerMeter("VU", mixerOutputVu, 186);
    }
}

void drawMixer()
{
    previousScreen = SCREEN_HOME;
    currentScreen = SCREEN_MIXER;
    tft.fillScreen(UI_BACKGROUND);
    drawHeader("MIXER");
    redrawMixerFader(0);
    redrawMixerFader(1);
    redrawMixerFader(2);
    drawNavigationButtons();
}

void updateMixerFader(uint8_t fader, int16_t x)
{
    if (fader == 0)
        mixerMusicVolume = constrain((x - 18) * 100 / 284, 0, 100);
    else if (fader == 1)
        mixerMicVolume = constrain((x - 18) * 100 / 284, 0, 100);
    else
        mixerOutputVolume = constrain((x - 18) * 21 / 284, 0, 21);

    redrawMixerFader(fader);
}

// ============================================================
// BASS PAGE  (tuner left half, effect buttons right half)
// ============================================================

// Layout constants shared by drawing and touch handling
#define BASS_PANEL_TOP     42
#define BASS_PANEL_BOTTOM  212
#define BASS_SPLIT_X       160

#define BASS_FX_BTN_X      166
#define BASS_FX_BTN_W      149
#define BASS_FX_BTN_H      24
#define BASS_FX_BTN_TOP    46
#define BASS_FX_BTN_GAP    3

int16_t bassEffectButtonY(uint8_t slot)
{
    return BASS_FX_BTN_TOP + slot * (BASS_FX_BTN_H + BASS_FX_BTN_GAP);
}

// Right half: six coloured effect slots
void drawBassEffectButtons()
{
    for (uint8_t slot = 0; slot < BASS_FX_COUNT; slot++)
    {
        int16_t y = bassEffectButtonY(slot);
        bool selected = (slot == bassSelectedSlot);

        tft.fillRoundRect(BASS_FX_BTN_X, y, BASS_FX_BTN_W, BASS_FX_BTN_H, 5,
                          bassEffectColours[slot]);

        // Selected slot gets a fat white outline + indicator dot
        tft.drawRoundRect(BASS_FX_BTN_X - 1, y - 1, BASS_FX_BTN_W + 2, BASS_FX_BTN_H + 2, 6,
                          selected ? ILI9341_WHITE : UI_PANEL_EDGE);
        if (selected)
        {
            tft.drawRoundRect(BASS_FX_BTN_X - 2, y - 2, BASS_FX_BTN_W + 4, BASS_FX_BTN_H + 4, 7,
                              ILI9341_WHITE);
            tft.fillCircle(BASS_FX_BTN_X + 12, y + BASS_FX_BTN_H / 2, 4, ILI9341_WHITE);
        }

        tft.setTextColor(ILI9341_WHITE);
        tft.setTextSize(2);
        int16_t textWidth = strlen(bassEffectNames[slot]) * 12;
        tft.setCursor(BASS_FX_BTN_X + (BASS_FX_BTN_W - textWidth) / 2 + (selected ? 6 : 0),
                      y + (BASS_FX_BTN_H - 16) / 2);
        tft.print(bassEffectNames[slot]);
    }
}

// Left half: tuner readout (note, octave, Hz, cents, level meter)
void drawBassTuner()
{
    const int16_t leftX = 5;
    const int16_t leftW = BASS_SPLIT_X - 5 - 5;   // ~150 px

    tft.fillRect(leftX, BASS_PANEL_TOP, leftW, BASS_PANEL_BOTTOM - BASS_PANEL_TOP, UI_BACKGROUND);
    tft.drawRoundRect(leftX, BASS_PANEL_TOP, leftW, BASS_PANEL_BOTTOM - BASS_PANEL_TOP, 6, UI_PANEL_EDGE);

    tft.setTextColor(UI_MUTED);
    tft.setTextSize(1);
    tft.setCursor(leftX + 6, BASS_PANEL_TOP + 6);
    tft.print(bassTunerEnabled ? "TUNER ON" : "TUNER OFF");

    // ---- big note name + octave ----
    char noteBuf[6];
    if (bassTunerReady)
        snprintf(noteBuf, sizeof(noteBuf), "%s%d", bassNoteNames[bassTunerNote], bassTunerOctave);
    else
        strcpy(noteBuf, "--");

    tft.fillRect(leftX + 6, BASS_PANEL_TOP + 20, leftW - 12, 62, UI_BACKGROUND);
    tft.setTextColor(bassTunerReady ? ILI9341_WHITE : UI_MUTED);
    tft.setTextSize(5);
    int16_t noteWidth = strlen(noteBuf) * 30;
    tft.setCursor(leftX + (leftW - noteWidth) / 2, BASS_PANEL_TOP + 26);
    tft.print(noteBuf);

    // ---- detected frequency ----
    char hzBuf[16];
    if (bassTunerReady) snprintf(hzBuf, sizeof(hzBuf), "%u Hz", bassTunerHz);
    else                strcpy(hzBuf, "--- Hz");

    tft.fillRect(leftX + 6, BASS_PANEL_TOP + 84, leftW - 12, 12, UI_BACKGROUND);
    tft.setTextColor(UI_MUTED);
    tft.setTextSize(1);
    tft.setCursor(leftX + (leftW - (int16_t)strlen(hzBuf) * 6) / 2, BASS_PANEL_TOP + 86);
    tft.print(hzBuf);

    // ---- cents needle ----
    const int16_t centreX = leftX + leftW / 2;
    const int16_t sliderY = BASS_PANEL_TOP + 116;
    const int16_t halfSpan = 62;

    tft.fillRect(leftX + 6, sliderY - 8, leftW - 12, 26, UI_BACKGROUND);
    tft.drawFastHLine(centreX - halfSpan, sliderY, halfSpan * 2, UI_PANEL_EDGE);
    tft.drawFastVLine(centreX, sliderY - 6, 12, UI_MUTED);

    // Green when in tune, amber when close, red when off
    int16_t needleX = centreX;
    uint16_t needleColour = UI_MUTED;

    if (bassTunerReady)
    {
        int cents = constrain((int)bassTunerCents, -50, 50);
        needleX = centreX + (int16_t)((int32_t)cents * halfSpan / 50);
        int absCents = abs(cents);
        needleColour = absCents <= 5 ? ILI9341_GREEN
                     : absCents <= 20 ? ILI9341_YELLOW
                                      : ILI9341_RED;
    }

    tft.fillCircle(needleX, sliderY, 5, needleColour);

    // cents text
    char centBuf[10];
    if (bassTunerReady) snprintf(centBuf, sizeof(centBuf), "%+d", bassTunerCents);
    else                strcpy(centBuf, "--");

    tft.setTextColor(needleColour);
    tft.setTextSize(1);
    tft.setCursor(centreX - (int16_t)(strlen(centBuf) * 3), sliderY + 12);
    tft.print(centBuf);

    // ---- input level meter ----
    const int16_t meterY = sliderY + 32;
    tft.setTextColor(UI_MUTED);
    tft.setCursor(leftX + 6, meterY - 10);
    tft.print("LEVEL");

    tft.fillRoundRect(leftX + 6, meterY, leftW - 12, 8, 3, UI_PANEL);
    tft.drawRoundRect(leftX + 6, meterY, leftW - 12, 8, 3, UI_PANEL_EDGE);
    uint8_t level = mixerBassVu;
    int16_t fill = (leftW - 16) * min((uint8_t)100, level) / 100;
    if (fill > 0)
        tft.fillRect(leftX + 8, meterY + 2, fill, 4,
                     level >= 95 ? ILI9341_RED : ILI9341_GREEN);
}

void drawMic()
{
    previousScreen = SCREEN_HOME;
    currentScreen = SCREEN_MIC;
    tft.fillScreen(UI_BACKGROUND);
    drawHeader("BASS");

    drawBassTuner();
    drawBassEffectButtons();

    drawNavigationButtons();
}

// ----------------NAVIGATION----------------

void drawNavigationButtons()
{
    const int16_t navY = 215;

    tft.fillRoundRect(5, navY, 70, 20, 5, 0xA145);
    tft.fillRoundRect(80, navY, 70, 20, 5, UI_ACCENT);
    tft.fillRoundRect(155, navY, 160, 20, 5, 0x7BE0);

    tft.drawRoundRect(5, navY, 70, 20, 5, UI_PANEL_EDGE);
    tft.drawRoundRect(80, navY, 70, 20, 5, UI_PANEL_EDGE);
    tft.drawRoundRect(155, navY, 160, 20, 5, 0x7BE0);

    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);

    tft.setCursor(20, navY + 5);
    tft.print("HOME");
    tft.setCursor(94, navY + 5);
    tft.print("BACK");
    tft.setCursor(204, navY + 5);
    tft.print("NOW PLAYING");
}

// Bottom nav touch, shared by every screen
void handleNavTouch(int16_t x)
{
    if (x < 80) drawHome();
    else if (x >= 160) drawNowPlaying();
    else goBack();
}

// ----------------LIST HELPERS (shared by all list screens, including SD)----------------

bool isListScreen()
{
    switch (currentScreen)
    {
        case SCREEN_PLAYLISTS: case SCREEN_ARTISTS: case SCREEN_ALBUMS:
        case SCREEN_SONGS: case SCREEN_RADIO: case SCREEN_RECENT: case SCREEN_SD:
            return true;
        default:
            return false;
    }
}

int listCount()
{
    switch (currentScreen)
    {
        case SCREEN_PLAYLISTS: return playlistCount;
        case SCREEN_ARTISTS:   return artistCount;
        case SCREEN_ALBUMS:
        case SCREEN_RECENT:    return albumCount;
        case SCREEN_SONGS:     return songCount;
        case SCREEN_RADIO:     return radioCount;
        case SCREEN_SD:        return sdFileCount;
        default:               return 0;
    }
}

int* listOffsetPtr()
{
    switch (currentScreen)
    {
        case SCREEN_PLAYLISTS: return &playlistOffset;
        case SCREEN_ARTISTS:   return &artistOffset;
        case SCREEN_ALBUMS:
        case SCREEN_RECENT:    return &albumOffset;
        case SCREEN_SONGS:     return &songOffset;
        case SCREEN_RADIO:     return &radioOffset;
        case SCREEN_SD:        return &sdOffset;
        default:               return nullptr;
    }
}

void redrawList()
{
    if (currentScreen == SCREEN_SD) drawSD(false);
    else drawListArea();
}

void scrollCurrentList(int direction)
{
    int* offset = listOffsetPtr();
    if (!offset) return;

    int old = *offset;
    *offset = constrain(*offset + direction, 0, max(0, listCount() - 5));

    if (*offset != old) redrawList();
}

void setListOffsetFromScrollbar(int16_t y)
{
    const int visibleItems = 5;
    const int16_t trackY = 43;
    const int16_t trackHeight = 165;

    int* offsetPtr = listOffsetPtr();
    int itemCount = listCount();

    if (!offsetPtr || itemCount <= visibleItems) return;

    const int16_t thumbHeight = max(24, trackHeight * visibleItems / itemCount);
    const int16_t travel = trackHeight - thumbHeight;
    const int maxOffset = itemCount - visibleItems;

    int16_t dragMinY = trackY + thumbHeight / 2;
    int16_t dragMaxY = trackY + trackHeight - thumbHeight / 2;
    int16_t clampedY = constrain(y, dragMinY, dragMaxY);

    int offset = travel > 0 ? ((clampedY - dragMinY) * maxOffset / travel) : 0;

    if (offset != *offsetPtr)
    {
        *offsetPtr = offset;
        redrawList();
    }
}

void drawListScrollbar(int itemCount, int offset)
{
    const int visibleItems = 5;
    const int16_t trackX = 304;
    const int16_t trackY = 43;
    const int16_t trackWidth = 14;
    const int16_t trackHeight = 165;

    tft.fillRect(trackX - 1, trackY - 1, trackWidth + 2, trackHeight + 2, UI_BACKGROUND);

    if (itemCount <= visibleItems) return;

    const int16_t thumbHeight = max(24, trackHeight * visibleItems / itemCount);
    const int16_t travel = trackHeight - thumbHeight;
    const int maxOffset = itemCount - visibleItems;
    const int16_t thumbY = trackY + (travel * offset / maxOffset);

    tft.fillRoundRect(trackX, trackY, trackWidth, trackHeight, 7, ILI9341_DARKGREY);
    tft.fillRoundRect(trackX, thumbY, trackWidth, thumbHeight, 7, ILI9341_WHITE);
}

// ----------------PLACEHOLDER / ERROR----------------

void drawCategoryPlaceholder(const char* title)
{
    currentScreen = SCREEN_HOME;

    tft.fillScreen(UI_BACKGROUND);
    drawHeader(title);

    tft.setTextColor(ILI9341_YELLOW);
    tft.setTextSize(2);
    tft.setCursor(100, 110);
    tft.print("COMING SOON");

    tft.fillRoundRect(5, 205, 70, 28, 5, ILI9341_RED);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(20, 215);
    tft.print("HOME");
}

void drawLoadError(const char* title)
{
    currentScreen = SCREEN_HOME;

    tft.fillScreen(ILI9341_BLACK);
    drawHeader(title);

    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(2);
    tft.setCursor(100, 110);
    tft.print("LOAD ERROR");

    tft.fillRoundRect(5, 205, 70, 28, 5, ILI9341_RED);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(20, 215);
    tft.print("HOME");
}

// ----------------NAVIDROME API----------------

String makeApiURL(const String& endpoint)
{
    String url;

    url += "http://";
    url += NAVIDROME_HOST;
    url += ":";
    url += String(NAVIDROME_PORT);
    url += "/rest/";
    url += endpoint;
    url += (endpoint.indexOf('?') >= 0) ? "&u=" : "?u=";
    url += NAVIDROME_USER;
    url += "&p=";
    url += NAVIDROME_PASSWORD;
    url += "&v=";
    url += API_VERSION;
    url += "&c=";
    url += CLIENT_NAME;
    url += "&f=json&maxBitRate=320&format=mp3&estimateContentLength=true";


    return url;
}

bool navidromeRequest(const String& endpoint, String& response)
{
    HTTPClient http;
    String url = makeApiURL(endpoint);

    http.begin(url);
    http.useHTTP10(true);
    http.setConnectTimeout(5000);
    http.setTimeout(10000);

    int httpCode = http.GET();

    if (httpCode != HTTP_CODE_OK)
    {
        Serial.printf("[NAVIDROME] %s HTTP error: %d\n", endpoint.c_str(), httpCode);
        http.end();
        return false;
    }

    int contentLength = http.getSize();

    response = "";
    response.reserve(contentLength > 0 ? contentLength : 70000);

    WiFiClient* stream = http.getStreamPtr();
    uint32_t lastData = millis();

    while (http.connected() || stream->available())
    {
        size_t available = stream->available();

        if (available > 0)
        {
            char buffer[512];
            size_t bytesToRead = min(available, sizeof(buffer));
            size_t bytesRead = stream->readBytes(buffer, bytesToRead);

            response.concat(buffer, bytesRead);
            lastData = millis();
        }
        else if (millis() - lastData > 10000)
        {
            break;
        }
        else
        {
            delay(1);
        }
    }

    http.end();
    response.trim();
    Serial.printf("[NAVIDROME] %s response: %u bytes\n",
                  endpoint.c_str(), (unsigned)response.length());
    return true;
}

void stopPlaybackForLibraryRequest()
{
    bool playbackActive = nowPlayingIsRadio || sdPlaybackActive ||
                          selectedSong >= 0 || audio.isRunning();
    if (!playbackActive) return;

    audio.stopSong();
    nowPlayingIsRadio = false;
    sdPlaybackActive = false;
    currentSDFilePath = "";
    radioMetadataDirty = false;
    stereoLeftVu = 0;
    stereoRightVu = 0;
}

void reportNavidromePlayback(bool submission)
{
    if (selectedSong < 0 || selectedSong >= songCount ||
        !navidromeNowPlayingReported)
        return;

    String endpoint = "scrobble?id=";
    endpoint += songs[selectedSong].id;
    endpoint += "&submission=";
    endpoint += submission ? "true" : "false";

    String response;
    bool reported = navidromeRequest(endpoint, response);

    Serial.print("[NAVIDROME] Scrobble ");
    Serial.print(submission ? "submitted" : "now playing");
    Serial.println(reported ? " OK" : " FAILED");

    if (submission) navidromeNowPlayingReported = false;
}

void readSongArray(JsonArray songList)
{
    for (JsonObject song : songList)
    {
        if (songCount >= 700) break;

        songs[songCount].id       = song["id"].as<String>();
        songs[songCount].title    = song["title"].as<String>();
        songs[songCount].artist   = song["artist"].as<String>();
        songs[songCount].album    = song["album"].as<String>();
        songs[songCount].duration = song["duration"] | 0;

        songCount++;
    }
}

bool loadArtists()
{
    artistCount = 0;
    artistOffset = 0;
    stopPlaybackForLibraryRequest();

    HTTPClient http;
    String url = makeApiURL("getArtists");

    http.begin(url);
    http.useHTTP10(true);
    http.setConnectTimeout(5000);
    http.setTimeout(10000);

    if (http.GET() != HTTP_CODE_OK)
    {
        http.end();
        return false;
    }

    JsonDocument filter;
    filter["subsonic-response"]["artists"]["index"][0]["artist"][0]["id"] = true;
    filter["subsonic-response"]["artists"]["index"][0]["artist"][0]["name"] = true;

    JsonDocument doc;
    WiFiClient* stream = http.getStreamPtr();

    DeserializationError error =
        deserializeJson(doc, *stream, DeserializationOption::Filter(filter));

    http.end();

    if (error) return false;

    JsonArray indexes = doc["subsonic-response"]["artists"]["index"];

    for (JsonObject index : indexes)
    {
        JsonArray artistList = index["artist"];

        for (JsonObject artist : artistList)
        {
            if (artistCount >= 500) break;

            artists[artistCount].id   = artist["id"].as<String>();
            artists[artistCount].name = artist["name"].as<String>();
            artistCount++;
        }

        if (artistCount >= 500) break;
    }

    return artistCount > 0;
}

bool loadPlaylists()
{
    playlistCount = 0;
    playlistOffset = 0;

    stopPlaybackForLibraryRequest();

    String response;
    if (!navidromeRequest("getPlaylists", response)) return false;

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, response.c_str(), response.length());
    if (error)
    {
        Serial.print("[NAVIDROME] getPlaylists JSON error: ");
        Serial.println(error.c_str());
        return false;
    }

    JsonArray playlistList = doc["subsonic-response"]["playlists"]["playlist"];

    for (JsonObject playlist : playlistList)
    {
        if (playlistCount >= 40) break;

        playlists[playlistCount].id        = playlist["id"].as<String>();
        playlists[playlistCount].name      = playlist["name"].as<String>();
        playlists[playlistCount].songCount = playlist["songCount"] | 0;
        playlistCount++;
    }

    return playlistCount > 0;
}

bool loadPlaylistSongs(String playlistID)
{
    songCount = 0;
    songOffset = 0;

    String endpoint = "getPlaylist?id=";
    endpoint += playlistID;

    HTTPClient http;
    String url = makeApiURL(endpoint.c_str());

    http.begin(url);
    http.useHTTP10(true);
    http.setConnectTimeout(5000);
    http.setTimeout(10000);

    if (http.GET() != HTTP_CODE_OK)
    {
        http.end();
        return false;
    }

    JsonDocument filter;
    filter["subsonic-response"]["playlist"]["entry"][0]["id"] = true;
    filter["subsonic-response"]["playlist"]["entry"][0]["title"] = true;
    filter["subsonic-response"]["playlist"]["entry"][0]["artist"] = true;
    filter["subsonic-response"]["playlist"]["entry"][0]["album"] = true;
    filter["subsonic-response"]["playlist"]["entry"][0]["duration"] = true;

    JsonDocument doc;
    WiFiClient* stream = http.getStreamPtr();

    DeserializationError error =
        deserializeJson(doc, *stream, DeserializationOption::Filter(filter));

    http.end();

    if (error) return false;

    readSongArray(doc["subsonic-response"]["playlist"]["entry"]);

    return songCount > 0;
}

bool loadRadioStations()
{
    radioCount = 0;
    radioOffset = 0;
    stopPlaybackForLibraryRequest();

    String response;
    if (!navidromeRequest("getInternetRadioStations", response)) return false;

    JsonDocument doc;
    if (deserializeJson(doc, response.c_str(), response.length())) return false;

    JsonArray stationList =
        doc["subsonic-response"]["internetRadioStations"]["internetRadioStation"];

    for (JsonObject station : stationList)
    {
        if (radioCount >= 40) break;

        radios[radioCount].id        = station["id"].as<String>();
        radios[radioCount].name      = station["name"].as<String>();
        radios[radioCount].streamUrl = station["streamUrl"].as<String>();
        radioCount++;
    }

    return radioCount > 0;
}

bool loadRecentAlbums()
{
    albumCount = 0;
    albumOffset = 0;
    stopPlaybackForLibraryRequest();

    String response;
    if (!navidromeRequest("getAlbumList2?type=newest&size=40", response)) return false;

    JsonDocument doc;
    if (deserializeJson(doc, response.c_str(), response.length())) return false;

    JsonArray albumList = doc["subsonic-response"]["albumList2"]["album"];

    for (JsonObject album : albumList)
    {
        if (albumCount >= 40) break;

        albums[albumCount].id   = album["id"].as<String>();
        albums[albumCount].name = album["name"].as<String>();
        albumCount++;
    }

    return albumCount > 0;
}

bool loadAlbums(String artistID)
{
    albumCount = 0;
    albumOffset = 0;

    String endpoint = "getArtist?id=";
    endpoint += artistID;

    String response;
    if (!navidromeRequest(endpoint.c_str(), response)) return false;

    JsonDocument doc;
    if (deserializeJson(doc, response.c_str(), response.length())) return false;

    JsonArray albumList = doc["subsonic-response"]["artist"]["album"];

    for (JsonObject album : albumList)
    {
        if (albumCount >= 40) break;

        albums[albumCount].id   = album["id"].as<String>();
        albums[albumCount].name = album["name"].as<String>();
        albumCount++;
    }

    return albumCount > 0;
}

bool loadSongs(String albumID)
{
    songCount = 0;
    songOffset = 0;

    String endpoint = "getAlbum?id=";
    endpoint += albumID;

    String response;
    if (!navidromeRequest(endpoint.c_str(), response)) return false;

    JsonDocument doc;
    if (deserializeJson(doc, response.c_str(), response.length())) return false;

    readSongArray(doc["subsonic-response"]["album"]["song"]);

    return songCount > 0;
}

// -------------------DRAW LISTS-----------------------

void drawListArea()
{
    int itemCount = listCount();
    int offset = *listOffsetPtr();

    const int visibleItems = 5;

    tft.fillRect(0, 39, SCREEN_W, 174, UI_BACKGROUND);

    for (int row = 0; row < visibleItems; row++)
    {
        int index = offset + row;
        int y = 43 + row * 33;

        if (index >= itemCount) continue;

        tft.fillRoundRect(5, y, 298, 29, 5, UI_PANEL);
        tft.drawRoundRect(5, y, 298, 29, 5, UI_PANEL_EDGE);

        tft.setTextColor(ILI9341_WHITE);
        tft.setTextSize(1);
        tft.setCursor(12, y + 10);

        switch (currentScreen)
        {
            case SCREEN_PLAYLISTS: tft.print(playlists[index].name); break;
            case SCREEN_ARTISTS:   tft.print(artists[index].name);   break;
            case SCREEN_ALBUMS:
            case SCREEN_RECENT:    tft.print(albums[index].name);    break;
            case SCREEN_SONGS:     tft.print(songs[index].title);    break;
            case SCREEN_RADIO:     tft.print(radios[index].name);    break;
            default: break;
        }
    }

    drawListScrollbar(itemCount, offset);
}

void drawListScreen(Screen screen, const char* title)
{
    currentScreen = screen;

    tft.fillScreen(UI_BACKGROUND);
    drawHeader(title);
    drawListArea();
    drawNavigationButtons();
}

void drawPlaylists()    { drawListScreen(SCREEN_PLAYLISTS, "PLAYLISTS"); }
void drawArtists()      { drawListScreen(SCREEN_ARTISTS, "ARTISTS"); }
void drawAlbums()       { drawListScreen(SCREEN_ALBUMS, "ALBUMS"); }
void drawRecentAlbums() { drawListScreen(SCREEN_RECENT, "RECENTLY ADDED"); }
void drawSongs()        { drawListScreen(SCREEN_SONGS, "SONGS"); }
void drawRadioStations(){ drawListScreen(SCREEN_RADIO, "RADIO"); }

// ---------------------NOW PLAYING CONTROLS-----------------

void drawNowPlayingControls()
{
    tft.fillRect(0, 150, SCREEN_W, 55, ILI9341_BLACK);

    auto drawShuffle = [](int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color)
    {
        int16_t left = x + 8;
        int16_t right = x + w - 8;
        int16_t top = y + 9;
        int16_t bot = y + h - 9;

        tft.drawLine(left, top, left + 5, top, color);
        tft.drawLine(left + 5, top, right - 8, bot, color);
        tft.drawLine(left + 5, top + 1, right - 8, bot + 1, color);
        tft.drawLine(right - 8, bot + 2, right - 2, bot + 2, color);

        tft.drawLine(left, bot, left + 5, bot, color);
        tft.drawLine(left + 5, bot, right - 8, top, color);
        tft.drawLine(left + 5, bot - 1, right - 8, top - 1, color);
        tft.drawLine(right - 8, top - 2, right - 2, top - 2, color);

        tft.fillTriangle(right - 8, top - 5, right - 8, top + 5, right + 1, top, color);
        tft.fillTriangle(right - 8, bot - 5, right - 8, bot + 5, right + 1, bot, color);
    };

    auto drawPrevious = [](int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color)
    {
        int16_t cx = x + w / 2;
        int16_t cy = y + h / 2;

        tft.drawFastVLine(x + 7, y + 8, h - 16, color);
        tft.fillTriangle(cx + 7, y + 8, cx + 7, y + h - 8, cx - 4, cy, color);
        tft.fillTriangle(cx - 2, y + 8, cx - 2, y + h - 8, cx - 13, cy, color);
    };

    auto drawPlay = [](int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color)
    {
        int16_t cx = x + w / 2;
        int16_t cy = y + h / 2;

        tft.fillTriangle(cx - 8, cy - 13, cx - 8, cy + 13, cx + 12, cy, color);
    };

    auto drawPause = [](int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color)
    {
        int16_t cx = x + w / 2;
        int16_t cy = y + h / 2;

        tft.fillRect(cx - 9, cy - 13, 7, 26, color);
        tft.fillRect(cx + 3, cy - 13, 7, 26, color);
    };

    auto drawNext = [](int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color)
    {
        int16_t cx = x + w / 2;
        int16_t cy = y + h / 2;

        tft.fillTriangle(cx - 7, y + 8, cx - 7, y + h - 8, cx + 4, cy, color);
        tft.fillTriangle(cx + 2, y + 8, cx + 2, y + h - 8, cx + 13, cy, color);
        tft.drawFastVLine(x + w - 7, y + 8, h - 16, color);
    };

    auto drawButtonBackground = [](Button button, uint16_t color)
    {
        tft.fillRoundRect(button.x, button.y, button.w, button.h, 6, color);
    };

    // Volume down
    drawButtonBackground(volumeDownButton, ILI9341_DARKCYAN);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(volumeDownButton.x + 12, volumeDownButton.y + 19);
    tft.print("VOL-");

    // Previous
    drawButtonBackground(prevButton, ILI9341_BLUE);
    drawPrevious(prevButton.x, prevButton.y, prevButton.w, prevButton.h, ILI9341_WHITE);

    // Shuffle
    drawButtonBackground(shuffleButton, shufflePlayback ? ILI9341_ORANGE : ILI9341_DARKGREY);
    drawShuffle(shuffleButton.x, shuffleButton.y, shuffleButton.w, shuffleButton.h, ILI9341_WHITE);

    // Play / pause
    drawButtonBackground(playButton, ILI9341_DARKGREEN);
    if (audio.isRunning())
        drawPause(playButton.x, playButton.y, playButton.w, playButton.h, ILI9341_WHITE);
    else
        drawPlay(playButton.x, playButton.y, playButton.w, playButton.h, ILI9341_WHITE);

    // Next
    drawButtonBackground(nextButton, ILI9341_BLUE);
    drawNext(nextButton.x, nextButton.y, nextButton.w, nextButton.h, ILI9341_WHITE);

    // Volume up
    drawButtonBackground(volumeUpButton, ILI9341_DARKCYAN);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(volumeUpButton.x + 12, volumeUpButton.y + 19);
    tft.print("VOL+");

    // Volume readout
    tft.fillRect(122, 205, 90, 10, UI_BACKGROUND);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(132, 205);
    tft.print("VOL ");
    tft.print(mixerOutputVolume);
}

// ----------------RADIO METADATA----------------

String truncateText(const String& text, uint8_t maxChars)
{
    if (text.length() <= maxChars) return text;
    if (maxChars <= 3) return text.substring(0, maxChars);
    return text.substring(0, maxChars - 3) + "...";
}

void drawMarqueeText(int16_t x, int16_t y, int16_t maxWidth, const String& text,
                     uint8_t textSize, uint16_t color, int16_t& scrollOffset,
                     uint32_t& lastScrollMs)
{
    if (text.length() == 0) return;

    tft.setTextColor(color);
    tft.setTextSize(textSize);

    int16_t x1, y1;
    uint16_t textWidth, textHeight;
    tft.getTextBounds(text.c_str(), x, y, &x1, &y1, &textWidth, &textHeight);

    if ((int16_t)textWidth <= maxWidth)
    {
        tft.setCursor(x, y);
        tft.print(text);
        scrollOffset = 0;
        return;
    }

    if (millis() - lastScrollMs > 220)
    {
        lastScrollMs = millis();
        scrollOffset = (scrollOffset + 2) % (textWidth + 20);
    }

    int16_t drawX = x - scrollOffset;
    tft.setCursor(drawX, y);
    tft.print(text);

    if (drawX + (int16_t)textWidth < maxWidth + 6)
    {
        tft.setCursor(drawX + (int16_t)textWidth + 18, y);
        tft.print(text);
    }
}

void drawRadioMetadata()
{
    if (currentScreen != SCREEN_NOW_PLAYING || !nowPlayingIsRadio) return;

    tft.fillRect(0, 95, SCREEN_W, 60, UI_BACKGROUND);
    tft.setTextSize(1);

    String station = nowPlayingRadioStation.length() ? nowPlayingRadioStation : String("RADIO STATION");
    String artist = nowPlayingRadioArtist.length() ? nowPlayingRadioArtist : String("Unknown Artist");
    String song = nowPlayingRadioSong.length() ? nowPlayingRadioSong : String("Waiting for song metadata...");

    tft.setTextColor(UI_MUTED);
    tft.setCursor(10, 96);
    tft.print("STATION");
    tft.setCursor(60, 96);
    tft.setTextColor(audio.isRunning() ? ILI9341_GREEN : ILI9341_YELLOW);
    tft.print(audio.isRunning() ? "LIVE" : "LOAD");
    tft.setCursor(90, 96);
    tft.setTextColor(UI_MUTED);
    tft.print(nowPlayingBitrate.length() ? nowPlayingBitrate + "K" : "...");

    tft.setTextColor(ILI9341_WHITE);
    drawMarqueeText(10, 110, 220, station, 1, ILI9341_WHITE, nowPlayingStationScroll, nowPlayingStationScrollMs);
    drawMarqueeText(10, 122, 260, artist, 1, ILI9341_WHITE, nowPlayingArtistScroll, nowPlayingArtistScrollMs);
    drawMarqueeText(10, 134, 260, song, 1, ILI9341_WHITE, nowPlayingTitleScroll, nowPlayingTitleScrollMs);
}

void drawStereoVuBar(int16_t x, uint8_t value)
{
    const int16_t top = 52;
    const int16_t height = 91;
    const int16_t width = 10;
    int16_t filled = height * value / 100;

    tft.fillRect(x, top, width, height, UI_PANEL);
    tft.drawRect(x, top, width, height, UI_PANEL_EDGE);

    int16_t greenHeight = height * 75 / 100;
    int16_t yellowHeight = height * 15 / 100;

    int16_t greenFill = min(filled, greenHeight);
    int16_t yellowFill = filled > greenHeight
        ? min((int16_t)(filled - greenHeight), yellowHeight) : 0;
    int16_t redFill = filled > greenHeight + yellowHeight
        ? filled - greenHeight - yellowHeight : 0;

    if (greenFill > 0)
        tft.fillRect(x + 2, top + height - greenFill, width - 4, greenFill, ILI9341_GREEN);
    if (yellowFill > 0)
        tft.fillRect(x + 2, top + height - greenHeight - yellowFill,
                     width - 4, yellowFill, ILI9341_YELLOW);
    if (redFill > 0)
        tft.fillRect(x + 2, top, width - 4, redFill, ILI9341_RED);
}

void drawStereoVu()
{
    tft.fillRect(264, 49, 48, 104, UI_BACKGROUND);

    tft.setTextColor(UI_MUTED);
    tft.setTextSize(1);
    tft.setCursor(268, 145);
    tft.print("L");
    tft.setCursor(293, 145);
    tft.print("R");

    drawStereoVuBar(267, stereoLeftVu);
    drawStereoVuBar(292, stereoRightVu);
}

void audio_showstreamtitle(const char* title)
{
    nowPlayingRadioMetadata = String(title);

    String metadata = nowPlayingRadioMetadata;
    metadata.trim();

    int separator = metadata.indexOf(" - ");

    if (separator >= 0)
    {
        nowPlayingRadioArtist = metadata.substring(0, separator);
        nowPlayingRadioSong = metadata.substring(separator + 3);
        nowPlayingRadioArtist.trim();
        nowPlayingRadioSong.trim();
    }
    else
    {
        nowPlayingRadioArtist = "";
        nowPlayingRadioSong = metadata;
    }

    radioMetadataDirty = true;
}

void audio_showstation(const char* station)
{
    nowPlayingRadioStation = String(station);
    radioMetadataDirty = true;
}

void audio_bitrate(const char* bitrate)
{
    nowPlayingBitrate = String(bitrate);
    nowPlayingBitrate.trim();
    Serial.print("[RADIO] Bitrate: ");
    Serial.println(bitrate);
    if (currentScreen == SCREEN_NOW_PLAYING && nowPlayingIsRadio) drawRadioMetadata();
}

void audio_icyurl(const char* url)
{
    Serial.print("[RADIO] ICY URL: ");
    Serial.println(url);
}

void audio_lasthost(const char* host)
{
    Serial.print("[RADIO] Last host: ");
    Serial.println(host);
}

void audio_info(const char* message)
{
    Serial.print("[AUDIO] ");
    Serial.println(message);
}


// ----------------PLAYBACK PROGRESS----------------

void drawPlaybackProgress()
{
    uint32_t current = audio.getAudioCurrentTime();
    uint32_t duration = audio.getAudioFileDuration();

    const int16_t progressX = 10;
    const int16_t progressY = 120;
    const int16_t progressWidth = 300;

    tft.fillRect(progressX, progressY, progressWidth, 10, 0x39E7);

    if (duration > 0)
    {
        int16_t filled = ((int32_t)min(current, duration) * progressWidth) / duration;
        tft.fillRect(progressX, progressY, filled, 10, UI_ACCENT);
    }

    tft.fillRect(0, 131, SCREEN_W, 16, UI_BACKGROUND);

    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);

    tft.setCursor(10, 134);
    if (duration > 0)
    {
        tft.printf("%lu:%02lu / %lu:%02lu",
                   (unsigned long)(current / 60), (unsigned long)(current % 60),
                   (unsigned long)(duration / 60), (unsigned long)(duration % 60));
    }
    else
    {
        tft.print("00:00 / 00:00");
    }

    tft.setCursor(220, 134);
    if (progressScrubbing)
    {
        tft.print("SCRUB");
    }
    else if (userPaused)
    {
        tft.print("PAUSED");
    }
    else if (audio.isRunning())
    {
        tft.print("PLAYING");
    }
    else if (duration > 0)
    {
        tft.print("BUFFERING");
    }
    else
    {
        tft.print("READY");
    }
}

// ----------------NOW PLAYING----------------

void drawNowPlaying()
{
    currentScreen = SCREEN_NOW_PLAYING;

    tft.fillScreen(UI_BACKGROUND);

    drawHeader(nowPlayingIsRadio ? "ONLINE RADIO"
                                 : (sdPlaybackActive ? "SD PLAYBACK" : "NOW PLAYING"));

    drawHeaderButtons();

    tft.setTextColor(ILI9341_WHITE);

    if (nowPlayingIsRadio)
    {
        drawMarqueeText(10, 50, 220, nowPlayingRadioName, 2, ILI9341_WHITE,
                        nowPlayingStationScroll, nowPlayingStationScrollMs);

        drawRadioMetadata();
        drawStereoVu();
    }
    else if (sdPlaybackActive)
    {
        drawMarqueeText(10, 55, 260, getSDDisplayName(currentSDFilePath), 2,
                        ILI9341_WHITE, nowPlayingTitleScroll, nowPlayingTitleScrollMs);

        drawPlaybackProgress();
    }
    else if (selectedSong >= 0 && selectedSong < songCount)
    {
        Song& song = songs[selectedSong];

        drawMarqueeText(10, 50, 250,
                        song.artist.length() ? song.artist : String("Unknown Artist"),
                        2, ILI9341_WHITE, nowPlayingArtistScroll, nowPlayingArtistScrollMs);

        drawMarqueeText(10, 78, 260,
                        song.album.length() ? song.album : String("Unknown Album"),
                        1, UI_MUTED, nowPlayingAlbumScroll, nowPlayingAlbumScrollMs);

        drawMarqueeText(10, 94, 260,
                        song.title.length() ? song.title : String("Unknown Title"),
                        1, ILI9341_WHITE, nowPlayingTitleScroll, nowPlayingTitleScrollMs);

        drawPlaybackProgress();
    }

    drawNowPlayingControls();
    drawNavigationButtons();
    drawHeaderButtons();
}

// ----------------PLAY NAVIDROME SONG----------------

void playSong(int index)
{
    if (index < 0 || index >= songCount) return;

    // The sample rate can change between tracks, so end any recording
    if (recordingActive) stopRecording();

    if (currentScreen != SCREEN_NOW_PLAYING) previousScreen = currentScreen;

    nowPlayingIsRadio = false;
    sdPlaybackActive = false;
    currentSDFilePath = "";

    reportNavidromePlayback(true);
    selectedSong = index;
    songHasStarted = false;
    userPaused = false;
    autoAdvanceHandled = false;
    navidromeNowPlayingReported = false;

    Song& song = songs[index];

    audio.stopSong();

    String url;
    url += "http://";
    url += NAVIDROME_HOST;
    url += ":";
    url += String(NAVIDROME_PORT);
    url += "/rest/stream?id=";
    url += song.id;
    url += "&u=";
    url += NAVIDROME_USER;
    url += "&p=";
    url += NAVIDROME_PASSWORD;
    url += "&v=";
    url += API_VERSION;
    url += "&c=";
    url += CLIENT_NAME;
    url += "&f=json&maxBitRate=320&format=mp3&estimateContentLength=true";

    drawNowPlaying();

    bool connected = audio.connecttohost(url.c_str());

    Serial.print("[AUDIO] Stream: ");
    Serial.println(connected ? "OK" : "FAILED");
}

void playNextSong()
{
    if (songCount < 1) return;

    int nextIndex = selectedSong + 1;

    if (shufflePlayback && songCount > 1)
    {
        do { nextIndex = random(songCount); }
        while (nextIndex == selectedSong);
    }

    if (nextIndex < songCount) playSong(nextIndex);
}

void playRadioStation(int index)
{
    if (index < 0 || index >= radioCount) return;

    if (recordingActive) stopRecording();

    previousScreen = SCREEN_RADIO;

    nowPlayingIsRadio = true;
    sdPlaybackActive = false;
    currentSDFilePath = "";

    selectedRadioIndex = index;
    nowPlayingRadioName = radios[index].name;
    nowPlayingRadioTitle = "";
    nowPlayingRadioStation = "";
    nowPlayingRadioArtist = "";
    nowPlayingRadioSong = "";
    nowPlayingRadioMetadata = "";
    radioMetadataDirty = false;

    selectedSong = -1;
    songHasStarted = false;
    userPaused = false;
    autoAdvanceHandled = false;

    audio.stopSong();

    drawNowPlaying();

    bool connected = audio.connecttohost(radios[index].streamUrl.c_str());

    Serial.print("[AUDIO] Radio: ");
    Serial.println(connected ? "OK" : "FAILED");
}

// ----------------------GO BACK------------------------

void goBack()
{
    Screen target = previousScreen;
    previousScreen = SCREEN_HOME;

    switch (target)
    {
        case SCREEN_PLAYLISTS: drawPlaylists();    break;
        case SCREEN_ARTISTS:   drawArtists();      break;
        case SCREEN_ALBUMS:    drawAlbums();       break;
        case SCREEN_SONGS:     drawSongs();        break;
        case SCREEN_RADIO:     drawRadioStations();break;
        case SCREEN_RECENT:    drawRecentAlbums(); break;
        case SCREEN_SD:        drawSD();           break;
        case SCREEN_MIXER:     drawMixer();       break;
        case SCREEN_MIC:       drawMic();         break;
        default:               drawHome();         break;
    }
}

// ---------------------HANDLE TOUCH-----------------------

void handleTouch(int16_t x, int16_t y)
{
    // ---------------- HOME ----------------
    if (currentScreen == SCREEN_HOME)
    {
        if (x < 50 && y < 38) { drawSD(); return; }

        if (x >= 270 && y < 38)
        {
            toggleRecording();
            drawHome();
            return;
        }

        if (y >= 215) { handleNavTouch(x); return; }

        if (y >= 43 && y < 88)
        {
            if (x < 160)
            {
                if (loadArtists()) drawArtists();
                else drawCategoryPlaceholder("ARTISTS ERROR");
            }
            else
            {
                if (loadPlaylists()) drawPlaylists();
                else drawCategoryPlaceholder("PLAYLISTS ERROR");
            }
            return;
        }

        if (y >= 96 && y < 141)
        {
            if (x < 160)
            {
                if (loadRadioStations()) drawRadioStations();
                else drawCategoryPlaceholder("RADIO ERROR");
            }
            else
            {
                if (loadRecentAlbums()) drawRecentAlbums();
                else drawCategoryPlaceholder("RECENT ERROR");
            }
            return;
        }

        if (y >= 149 && y < 194)
        {
            if (x < 160) drawMixer();
            else drawMic();
            return;
        }

        return;
    }

    // ---------------- MIXER / MIC ----------------
    if (currentScreen == SCREEN_MIXER || currentScreen == SCREEN_MIC)
    {
        if (y >= 215) { handleNavTouch(x); return; }

        if (x < 50 && y < 38) { drawSD(); return; }

        if (x >= 270 && y < 38)
        {
            toggleRecording();
            if (currentScreen == SCREEN_MIXER) drawMixer();
            else drawMic();
            return;
        }

        if (currentScreen == SCREEN_MIXER)
        {
            if (y >= 60 && y < 94)
            {
                updateMixerFader(0, x);
            }
            else if (y >= 110 && y < 144)
            {
                updateMixerFader(1, x);
            }
            else if (y >= 160 && y < 194)
            {
                updateMixerFader(2, x);
            }
        }
        else
        {
            // Bass page: six coloured effect buttons on the right half
            if (x >= 5 && x < BASS_SPLIT_X &&
                y >= BASS_PANEL_TOP && y < BASS_PANEL_BOTTOM)
            {
                bassTunerEnabled = !bassTunerEnabled;
                bassTunerReady = false;
                bassTunerConfidence = 0;
                bassTunerDirty = false;
                drawBassTuner();
                return;
            }

            if (x >= BASS_FX_BTN_X && x < BASS_FX_BTN_X + BASS_FX_BTN_W)
            {
                for (uint8_t slot = 0; slot < BASS_FX_COUNT; slot++)
                {
                    int16_t buttonY = bassEffectButtonY(slot);
                    if (y >= buttonY && y < buttonY + BASS_FX_BTN_H)
                    {
                        bassSelectedSlot = slot;
                        setBassEffect(slot);
                        drawBassEffectButtons();
                        return;
                    }
                }
            }
        }

        return;
    }

    // ---------------- SD ----------------
    if (currentScreen == SCREEN_SD)
    {
        if (sdDialog != SD_DIALOG_NONE)
        {
            if (sdDialog == SD_DIALOG_CONFIRM_DELETE)
            {
                if (x >= 42 && x < 137 && y >= 137 && y < 167) { cancelSDDelete(); return; }
                if (x >= 183 && x < 278 && y >= 137 && y < 167) { confirmDeleteSDFile(); return; }
                return;
            }

            if (x >= 112 && x < 207 && y >= 137 && y < 167)
            {
                sdDialog = SD_DIALOG_NONE;
                sdDeleteIndex = -1;
                sdDialogFilename = "";
                drawSD(false);
            }
            return;
        }

        if (y >= 215) { handleNavTouch(x); return; }

        if (y >= 43 && y < 43 + 5 * 33)
        {
            int index = sdOffset + (y - 43) / 33;
            if (index >= sdFileCount) return;

            if (x >= 237 && x < 300) { requestDeleteSDFile(index); return; }
            if (x >= 5 && x < 237)   { playSDFile(index); return; }
        }

        return;
    }

    // ---------------- LIST SCREENS ----------------
    if (isListScreen())
    {
        if (y >= 215) { handleNavTouch(x); return; }

        if (y >= 43 && y < 43 + 5 * 33)
        {
            int index = *listOffsetPtr() + (y - 43) / 33;
            if (index >= listCount()) return;

            switch (currentScreen)
            {
                case SCREEN_PLAYLISTS:
                    previousScreen = SCREEN_PLAYLISTS;
                    if (loadPlaylistSongs(playlists[index].id)) drawSongs();
                    else drawLoadError("PLAYLIST ERROR");
                    break;

                case SCREEN_RADIO:
                    playRadioStation(index);
                    break;

                case SCREEN_ARTISTS:
                    selectedArtist = index;
                    previousScreen = SCREEN_ARTISTS;
                    if (loadAlbums(artists[index].id)) drawAlbums();
                    else drawLoadError("ALBUM ERROR");
                    break;

                case SCREEN_ALBUMS:
                    selectedAlbum = index;
                    previousScreen = SCREEN_ALBUMS;
                    if (loadSongs(albums[index].id)) drawSongs();
                    else drawLoadError("SONG ERROR");
                    break;

                case SCREEN_RECENT:
                    previousScreen = SCREEN_RECENT;
                    if (loadSongs(albums[index].id)) drawSongs();
                    else drawLoadError("SONG ERROR");
                    break;

                case SCREEN_SONGS:
                    playSong(index);
                    break;

                default: break;
            }
        }

        return;
    }

    // ---------------- NOW PLAYING ----------------
    if (currentScreen == SCREEN_NOW_PLAYING)
    {
        if (y >= 215)
        {
            if (x < 80) drawHome();
            else goBack();
            return;
        }

        // SD button
        if (x >= 3 && x <= 45 && y >= 3 && y <= 33)
        {
            drawSD();
            return;
        }

        // RECORD button
        if (x >= 275 && x <= 317 && y >= 3 && y <= 33)
        {
            toggleRecording();
            drawHeaderButtons();
            return;
        }

        // PLAY / PAUSE
        if (inButton(playButton, x, y))
        {
            audio.pauseResume();
            userPaused = !audio.isRunning();
            drawNowPlayingControls();
            return;
        }

        // SHUFFLE
        if (inButton(shuffleButton, x, y))
        {
            shufflePlayback = !shufflePlayback;
            drawNowPlayingControls();
            return;
        }

        // PREVIOUS
        if (inButton(prevButton, x, y))
        {
            if (nowPlayingIsRadio && radioCount > 0)
            {
                int previous = selectedRadioIndex - 1;
                if (previous < 0) previous = radioCount - 1;
                playRadioStation(previous);
            }
            else if (selectedSong > 0)
            {
                playSong(selectedSong - 1);
            }
            return;
        }

        // NEXT
        if (inButton(nextButton, x, y))
        {
            if (nowPlayingIsRadio && radioCount > 0)
                playRadioStation((selectedRadioIndex + 1) % radioCount);
            else
                playNextSong();
            return;
        }

        // SEEK / SCRUB
        if (y >= 100 && y <= 150 && x >= 10 && x <= 310)
        {
            uint32_t duration = audio.getAudioFileDuration();
            if (duration > 0)
            {
                uint32_t target = (uint32_t)(((x - 10) * (float)duration) / 300.0f);
                if (target != lastProgressScrubTime || abs(x - lastProgressScrubX) > 4)
                {
                    audio.setAudioPlayPosition((uint16_t)target);
                    lastProgressScrubTime = target;
                    lastProgressScrubX = x;
                    progressScrubbing = true;
                    drawPlaybackProgress();
                }
            }
            return;
        }

        // VOLUME DOWN
        if (inButton(volumeDownButton, x, y))
        {
            uint8_t volume = mixerOutputVolume;
            if (volume > 0) volume--;
            mixerOutputVolume = volume;
            drawNowPlayingControls();
            Serial.print("Volume: ");
            Serial.println(volume);
            return;
        }

        // VOLUME UP
        if (inButton(volumeUpButton, x, y))
        {
            uint8_t volume = mixerOutputVolume;
            if (volume < 21) volume++;
            mixerOutputVolume = volume;
            drawNowPlayingControls();
            Serial.print("Volume: ");
            Serial.println(volume);
            return;
        }
    }
}

// ----------------------WIFI----------------------


bool connectWiFi()
{
    Serial.println("Connecting WiFi...");

    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    uint32_t start = millis();

    while (WiFi.status() != WL_CONNECTED && millis() - start < 20000)
    {
        delay(250);
        Serial.print(".");
    }

    Serial.println();

    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.println("WiFi FAILED");
        return false;
    }

    Serial.println("WiFi connected");
    Serial.print("IP: ");
    Serial.println(WiFi.localIP());
    return true;
}

// ----------------------SPLASH----------------------

void drawCentred(const char* text, int16_t y, uint8_t size, uint16_t colour)
{
    tft.setTextColor(colour);
    tft.setTextSize(size);
    int16_t width = strlen(text) * 6 * size;
    tft.setCursor((SCREEN_W - width) / 2, y);
    tft.print(text);
}

void drawSplashScreen()
{
    tft.fillScreen(UI_BACKGROUND);

    drawCentred("DON'T PANIC", 15, 2, ILI9341_RED);
    drawCentred("Navidrome", 55, 3, ILI9341_WHITE);
    drawCentred("Client", 92, 2, ILI9341_WHITE);

    tft.fillRoundRect(95, 120, 130, 3, 2, UI_ACCENT);

    drawCentred("ESP32-S3 Music Player", 132, 1, UI_MUTED);

    drawCentred("\"Would it save you a lot of time", 155, 1, ILI9341_RED);
    drawCentred("if I just gave up", 170, 1, ILI9341_RED);
    drawCentred("and went mad now?\"", 185, 1, ILI9341_RED);
}

// ----------------------SETUP----------------------

void setup()
{
    Serial.begin(115200);
    delay(1000);

    randomSeed(esp_random());

    Serial.println();
    Serial.println("================================");
    Serial.println(" ESP32-S3 NAVIDROME PLAYER");
    Serial.println(" SD + MP3 RECORDER");
    Serial.println("================================");

    pinMode(TFT_BL, OUTPUT);
    digitalWrite(TFT_BL, HIGH);

    // Shared SPI bus
    SPI.begin(T_CLK, T_DO, T_DIN);

    touch.begin();
    touch.setRotation(1);

    tft.begin();
    tft.setRotation(1);
    tft.setTextWrap(false);
    tft.fillScreen(ILI9341_BLACK);

    drawSplashScreen();
    delay(2000);

    // Audio (Navidrome / SD / radio output on I2S port 0)
    bool audioPinsReady = audio.setPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);

    Serial.print("[AUDIO] I2S: ");
    Serial.println(audioPinsReady ? "OK" : "FAILED");

    audio.setVolume(21);

    // Bass input (PCM1808 ADC on I2S port 1) - processed independently of
    // the Navidrome stream. Capture runs on its own core-1 task.
    if (initBassInput())
    {
        xTaskCreatePinnedToCore(bassTask, "BassInput", 8192,
                                nullptr, 1, &bassTaskHandle, 1);
    }

    // SD
    initSD();

    // Recording ring buffer (PSRAM)
    recordRing = (uint8_t*)ps_malloc(RECORD_RING_BYTES);

    if (!recordRing)
    {
        Serial.println("[REC] PSRAM allocation FAILED");
    }
    else
    {
        Serial.print("[REC] Ring buffer: ");
        Serial.print(RECORD_RING_BYTES / 1024);
        Serial.println(" KB");

        // 32 KB stack: Shine needs far more than 8 KB
        xTaskCreatePinnedToCore(recordingTask, "MP3Recorder", 32768,
                                nullptr, 1, &recordingTaskHandle, 0);
    }

    // WiFi
    if (!connectWiFi())
    {
        tft.fillScreen(ILI9341_BLACK);
        tft.setTextColor(ILI9341_RED);
        tft.setTextSize(2);
        tft.setCursor(80, 100);
        tft.print("WIFI FAILED");
        return;
    }

    setupWebServer();
    drawHome();

    Serial.println();
    Serial.println("==============================");
    Serial.println("READY");
    Serial.print("SD: ");
    Serial.println(sdReady ? "READY" : "NOT FOUND");
    Serial.println("==============================");
}

// ----------------------LOOP----------------------

void loop()
{
    audio.loop();
    webServer.handleClient();

    // Refresh the play/pause icon when buffering changes playback state.
    static bool lastAudioRunning = false;
    bool audioRunning = audio.isRunning();

    if (currentScreen == SCREEN_NOW_PLAYING && audioRunning != lastAudioRunning)
        drawNowPlayingControls();

    lastAudioRunning = audioRunning;

    // ---------------- RADIO METADATA ----------------
    if (radioMetadataDirty)
    {
        radioMetadataDirty = false;

        if (currentScreen == SCREEN_NOW_PLAYING && nowPlayingIsRadio)
            drawRadioMetadata();
    }

    // ---------------- AUTO ADVANCE ----------------
    if (currentScreen == SCREEN_NOW_PLAYING && selectedSong >= 0 &&
        !nowPlayingIsRadio && !sdPlaybackActive)
    {
        if (audio.isRunning())
        {
            if (!songHasStarted)
            {
                navidromeNowPlayingReported = true;
                reportNavidromePlayback(false);
            }
            songHasStarted = true;
        }
        else if (songHasStarted && !userPaused && !autoAdvanceHandled)
        {
            autoAdvanceHandled = true;
            reportNavidromePlayback(true);
            playNextSong();
        }
    }

    // ---------------- SD PLAYBACK FINISHED ----------------
    if (sdPlaybackActive && currentScreen == SCREEN_NOW_PLAYING)
    {
        if (songHasStarted && !audio.isRunning() && !userPaused)
        {
            sdPlaybackActive = false;
            currentSDFilePath = "";
            songHasStarted = false;
        }
        else if (audio.isRunning())
        {
            songHasStarted = true;
        }
    }

    // ---------------- RECORD BUTTON UPDATE ----------------
    static bool lastRecordingState = false;

    if (recordingActive != lastRecordingState)
    {
        lastRecordingState = recordingActive;

        if (currentScreen == SCREEN_HOME) drawHome();
        else if (currentScreen == SCREEN_NOW_PLAYING) drawHeaderButtons();
        else if (currentScreen == SCREEN_MIXER || currentScreen == SCREEN_MIC) drawHeaderButtons();
    }

    // ---------------- PROGRESS ----------------
    static uint32_t lastProgressUpdate = 0;

    if (progressScrubbing && !touch.touched())
    {
        progressScrubbing = false;
        if (currentScreen == SCREEN_NOW_PLAYING) drawPlaybackProgress();
    }

    if (currentScreen == SCREEN_NOW_PLAYING && millis() - lastProgressUpdate >= 500)
    {
        if (nowPlayingIsRadio)
        {
            tft.fillRect(260, 38, 80, 11, UI_BACKGROUND);
            tft.setTextColor(ILI9341_RED);
            tft.setTextSize(1);
            tft.setCursor(268, 40);
            tft.print(audio.isRunning() ? "ON AIR" : "Off AIR");
        }
        else
        {
            drawPlaybackProgress();
        }

        lastProgressUpdate = millis();
    }

    static uint32_t lastStereoVuUpdate = 0;
    if (currentScreen == SCREEN_NOW_PLAYING && nowPlayingIsRadio &&
        millis() - lastStereoVuUpdate >= 80)
    {
        drawStereoVu();
        stereoLeftVu = stereoLeftVu > 8 ? stereoLeftVu - 8 : 0;
        stereoRightVu = stereoRightVu > 8 ? stereoRightVu - 8 : 0;
        lastStereoVuUpdate = millis();
    }

    static uint32_t lastMixerMeterUpdate = 0;
    if (currentScreen == SCREEN_MIXER && millis() - lastMixerMeterUpdate >= 80)
    {
        drawMixerMeter("VU", mixerMusicVu, 86);
        drawMixerMeter("VU", mixerBassVu, 136);
        drawMixerMeter("VU", mixerOutputVu, 186);

        mixerMusicVu = mixerMusicVu > 8 ? mixerMusicVu - 8 : 0;
        mixerOutputVu = mixerOutputVu > 8 ? mixerOutputVu - 8 : 0;
        lastMixerMeterUpdate = millis();
    }

    // Bass page: the tuner readout is refreshed when the analysis task
    // publishes a new result, throttled so the panel does not flicker.
    // An idle bass input sets no dirty flag, so it never repaints.
    static uint32_t lastTunerUpdate = 0;
    if (currentScreen == SCREEN_MIC && bassTunerDirty &&
        millis() - lastTunerUpdate >= 250)
    {
        bassTunerDirty = false;
        lastTunerUpdate = millis();
        drawBassTuner();
    }

    // ---------------- TOUCH STATE ----------------
    static bool wasTouched = false;
    static int16_t touchStartX = 0, touchStartY = 0;
    static int16_t touchLastX = 0;
    static int16_t touchLastY = 0, touchMinY = 0, touchMaxY = 0;
    static bool touchActionSent = false;
    static bool draggingScrollbar = false;
    static int8_t draggingMixerFader = -1;
    static int16_t lastMixerFaderX = -1;
    static int16_t swipeLastY = 0;
    static int16_t swipeAccumulated = 0;

    bool touched = touch.touched();

    // ---------------- TOUCH START ----------------
    if (touched && !wasTouched)
    {
        TS_Point point = touch.getPoint();

        touchStartX = constrain(map(point.x, TOUCH_MIN_X, TOUCH_MAX_X, 0, SCREEN_W - 1),
                                0, SCREEN_W - 1);
        touchStartY = constrain(map(point.y, TOUCH_MIN_Y, TOUCH_MAX_Y, 0, SCREEN_H - 1),
                                0, SCREEN_H - 1);

        touchLastX = touchStartX;
        touchLastY = touchStartY;
        touchMinY = touchStartY;
        touchMaxY = touchStartY;
        touchActionSent = false;

        draggingScrollbar = (touchStartX >= 298 && isListScreen() &&
                             !(currentScreen == SCREEN_SD && sdDialog != SD_DIALOG_NONE));
        draggingMixerFader = -1;

        if (currentScreen == SCREEN_MIXER && touchStartX >= 5 && touchStartX < 315)
        {
            if (touchStartY >= 60 && touchStartY < 94) draggingMixerFader = 0;
            else if (touchStartY >= 110 && touchStartY < 144) draggingMixerFader = 1;
            else if (touchStartY >= 160 && touchStartY < 194) draggingMixerFader = 2;

            if (draggingMixerFader >= 0)
            {
                updateMixerFader(draggingMixerFader, touchStartX);
                lastMixerFaderX = touchStartX;
                touchActionSent = true;
            }
        }

        swipeLastY = touchStartY;
        swipeAccumulated = 0;

        if (draggingScrollbar)
        {
            setListOffsetFromScrollbar(touchStartY);
            touchActionSent = true;
        }
    }

    // ---------------- TOUCH HELD ----------------
    if (touched)
    {
        TS_Point point = touch.getPoint();

        touchLastX = constrain(map(point.x, TOUCH_MIN_X, TOUCH_MAX_X, 0, SCREEN_W - 1),
                       0, SCREEN_W - 1);
        touchLastY = constrain(map(point.y, TOUCH_MIN_Y, TOUCH_MAX_Y, 0, SCREEN_H - 1),
                               0, SCREEN_H - 1);

        touchMinY = min(touchMinY, touchLastY);
        touchMaxY = max(touchMaxY, touchLastY);

        if (draggingMixerFader >= 0)
        {
            if (abs(touchLastX - lastMixerFaderX) >= 2)
            {
                updateMixerFader(draggingMixerFader, touchLastX);
                lastMixerFaderX = touchLastX;
            }
            touchActionSent = true;
        }
        else if (draggingScrollbar)
        {
            setListOffsetFromScrollbar(touchLastY);
        }
        else if (isListScreen() && !(currentScreen == SCREEN_SD && sdDialog != SD_DIALOG_NONE))
        {
            int16_t dy = touchLastY - swipeLastY;
            swipeAccumulated += dy;
            swipeLastY = touchLastY;

            if (abs(swipeAccumulated) >= 33)
            {
                int steps = swipeAccumulated / 33;

                scrollCurrentList(-steps);

                swipeAccumulated -= steps * 33;
                touchActionSent = true;
            }
        }
    }

    // ---------------- TOUCH RELEASE ----------------
    if (!touched && wasTouched)
    {
        if (draggingScrollbar)
        {
            draggingScrollbar = false;
            wasTouched = false;
            return;
        }

        if (draggingMixerFader >= 0)
        {
            draggingMixerFader = -1;
            wasTouched = false;
            return;
        }

        int16_t movement = touchMaxY - touchMinY;

        // A swipe has already scrolled while dragging; only taps act here
        if (movement <= 35 && !touchActionSent)
        {
            handleTouch(touchStartX, touchStartY);
        }
    }

    wasTouched = touched;

    vTaskDelay(pdMS_TO_TICKS(1));
}
//----------------------END OF FILE-----------------------
