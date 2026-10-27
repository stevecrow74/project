#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <WebServer.h>
#include <ArduinoOTA.h>

#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <XPT2046_Touchscreen.h>

#include "Audio.h"

// MP3 recording
#include "AudioTools.h"
#include "AudioTools/AudioCodecs/CodecMP3Shine.h"
// Bass input (PCM1808 ADC).
// codec-shine's types.h defines SQRT2 as a macro used by some audio-tools
// headers, so drop it before including the I2S stream implementation.
#include "AudioTools/CoreAudio/AudioI2S/I2SStream.h"
#undef SQRT2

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

// ---------------- FIRMWARE / OTA ----------------
// Shown in the web UI (the firmware's own version, distinct from API_VERSION)
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "1.0.0"
#endif

// mDNS name advertised for espota uploads. platformio.ini's esp32-s3-ota
// environment uploads to "<hostname>.local".
#define OTA_HOSTNAME "esp32-navidrome"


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
bool homeConnectionError = false;

// ---------------- DATA ----------------
struct NavArtist   { String id; String name; };
struct NavAlbum    { String id; String name; };
struct Song        { String id; String title; String artist; String album; uint32_t duration; };
struct Playlist    { String id; String name; uint16_t songCount; };
struct RadioStation{ String id; String name; String streamUrl; };

NavArtist    artists[500];
Playlist     playlists[40];
NavAlbum     albums[100];
Song         songs[900];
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
volatile uint32_t recordSampleRate      = 44100;
volatile uint8_t recordChannels         = 2;

// Diagnostics: how much PCM the audio hook delivered
volatile uint32_t cbCalls  = 0;
volatile uint32_t cbFrames = 0;

int mixerMusicVolume = 25; //  0-100, 25 is a good default for the PCM5101 output. The PCM5101's own volume control is set to 0 dB.
int mixerMicVolume = 25;   // bass blend into the PCM5101 output (audible by default)
uint8_t mixerOutputVolume = 11; // 21 max volume (0..21) for the PCM5101 output. The PCM5101's own volume control is set to 0 dB.
volatile uint8_t mixerMusicVu = 0;
volatile uint8_t mixerOutputVu = 0;
volatile uint8_t stereoLeftVu = 0;
volatile uint8_t stereoRightVu = 0;
volatile uint8_t mixerBassVu = 0;

// ============================================================
// BASS MODULE (PCM1808 ADC, separate from the Navidrome stream)
// ============================================================

#define BASS_I2S_PORT       I2S_NUM_1
#define BASS_SAMPLE_RATE    44100
#define BASS_EQ_BANDS       5
// Frames per I2S read. The ESP32 I2S driver caps a DMA buffer at 1024 BYTES,
// and each stereo 32-bit frame is 8 bytes, so keep this at or below 128 frames.
#define BASS_AUDIO_BUFFER   128

// 27 frames at 41 kHz reduces capture buffering while retaining three DMA blocks.
#define BASS_LATENCY_FRAMES 4

// The PCM1808 output is a hardware signal, NOT part of the Navidrome stream,
// so it is captured on its own I2S port by a dedicated task. That task
// publishes the effected mono signal into a lock-free ring buffer, which the
// PCM5101 output hook (audio_process_i2s) drains and mixes into the music.

I2SStream  bassI2s;

const uint16_t bassEqFrequencies[BASS_EQ_BANDS] = { 60, 250, 1000, 4000, 10000 };
const char* bassEqLabels[BASS_EQ_BANDS] = { "60", "250", "1k", "4k", "10k" };
volatile int8_t bassEqGainDb[BASS_EQ_BANDS] = { 0, 0, 0, 0, 0 };
volatile uint32_t bassEqRevision = 0;
// EQ bypass. When false the graphic EQ is skipped entirely, so the bass passes
// through untouched even with the band gains still stored and drawn. Toggled
// from the chip in the EQ panel header (or the web UI).
volatile bool bassEqEnabled = true;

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
#define BASS_MIX_TRIM 6.5f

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

volatile uint8_t bassEffectsEnabled = 0;

TaskHandle_t bassTaskHandle = nullptr;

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
void drawBassEq();
void drawBassEqChip();
bool bassEqChipAtTouch(int16_t x, int16_t y);
bool toggleBassEq();
bool setBassEqGain(uint8_t band, int gainDb);
int8_t bassEqBandAtX(int16_t x);
bool setBassEqFromTouch(uint8_t band, int16_t y);
void redrawMixerFader(uint8_t fader);
bool initBassInput();
void setBassEffect(uint8_t effect);
void bassMixPush(const int16_t* samples, size_t count);
int16_t bassMixPull(float step);
void drawBassEffectButtons();
void drawBassFxPanel();
void drawBassLeftPanel();
void drawBassFxModelChip(uint8_t effect);
bool bassFxModelChipAtTouch(int16_t x, int16_t y);
bool setBassFxModel(uint8_t effect, uint8_t model);
void nextBassFxModel(uint8_t effect);
void drawBassFxSlider(uint8_t effect, uint8_t param);
int16_t bassFxSliderY(uint8_t param);
int8_t bassFxParamAtTouch(int16_t x, int16_t y, uint8_t& effect);
bool setBassFxFromTouch(uint8_t effect, uint8_t param, int16_t x);
bool setBassFxParam(uint8_t effect, uint8_t param, int value);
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
bool checkNavidromeConnection();
void setupWebServer();
void startOTA();
void handleOTA();

bool setBassEqGain(uint8_t band, int gainDb)
{
    if (band >= BASS_EQ_BANDS) return false;

    int8_t gain = (int8_t)constrain(gainDb, -12, 12);
    if (bassEqGainDb[band] == gain) return false;

    bassEqGainDb[band] = gain;
    __sync_synchronize();
    bassEqRevision++;
    return true;
}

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
        recordingRequested = false;
        recordingStopRequested = false;
        recordingTaskHandle = nullptr;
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
            if (recordingStopRequested)
            {
                recordingRequested = false;
                recordingStopRequested = false;
                free(workBuffer);
                recordingTaskHandle = nullptr;
                vTaskDelete(nullptr);
                return;
            }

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
                    recordingRequested = false;
                    recordingStopRequested = false;
                }
                else if (!recOut.begin(recordingFile))
                {
                    Serial.println("[REC] Could not allocate output buffer");
                    recordingFile.close();
                    SD.remove(currentRecordingFilename);
                    currentRecordingFilename = "";
                    recordingError = true;
                    recordingRequested = false;
                    recordingStopRequested = false;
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
                        if (recordingFile) recordingFile.close();
                        SD.remove(currentRecordingFilename);
                        currentRecordingFilename = "";
                        recordingError = true;
                        recordingRequested = false;
                        recordingStopRequested = false;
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

            recordingRequested = false;
            if (!recordingActive)
            {
                recordingStopRequested = false;
                free(workBuffer);
                recordingTaskHandle = nullptr;
                vTaskDelete(nullptr);
                return;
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
            recordingRequested = false;
            recordingStopRequested = false;

            Serial.println("[REC] Recording stopped");
            Serial.print("[REC] File: ");
            Serial.println(currentRecordingFilename);
            Serial.print("[REC] Dropped bytes: ");
            Serial.println(recordingDroppedBytes);
            currentRecordingFilename = "";

            free(workBuffer);
            recordingTaskHandle = nullptr;
            vTaskDelete(nullptr);
            return;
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

    if (recordingActive || recordingRequested) return true;

    if (recordingTaskHandle)
    {
        Serial.println("[REC] Recorder task is stopping");
        return false;
    }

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

    BaseType_t taskCreated = xTaskCreatePinnedToCore(
        recordingTask, "MP3Recorder", 32768, nullptr, 1, &recordingTaskHandle, 0);
    if (taskCreated != pdPASS)
    {
        recordingRequested = false;
        recordingError = true;
        recordingTaskHandle = nullptr;
        Serial.println("[REC] Could not create recorder task");
        return false;
    }

    Serial.printf("[REC] Requested at %u Hz\n", (unsigned)recordSampleRate);
    return true;
}

void stopRecording()
{
    if (recordingActive || recordingRequested)
        recordingStopRequested = true;
}

void toggleRecording()
{
    if (recordingActive || recordingRequested) stopRecording();
    else startRecording();
}
enum BassFxParam : uint8_t
{
    BASS_FX_PARAM_A,
    BASS_FX_PARAM_B,
    BASS_FX_PARAM_C,
    BASS_FX_PARAMS_PER_EFFECT
};

struct BassFxParamSpec
{
    const char* label;      // short name under the slider
    int16_t     minValue;
    int16_t     maxValue;
    const char* unit;       // drawn next to the numeric readout
};

// Indexed [effect][param]. CLEAN has no controls: its left panel is the EQ.
static const BassFxParamSpec bassFxParamSpecs[BASS_FX_COUNT][BASS_FX_PARAMS_PER_EFFECT] =
{
    // CLEAN
    {
        { "",     0,   0, "" },
        { "",     0,   0, "" },
        { "",     0,   0, "" }
    },
    // DRIVE
    {
        { "GAIN", 1,   8, "x" },
        { "TONE", 0, 100, "%" },
        { "LEVEL", -12, 12, "dB" }
    },
    // FUZZ
    {
        { "GAIN", 1,  12, "x" },
        { "BIAS", 0, 100, "%" },
        { "LEVEL", -12, 12, "dB" }
    },
    // CHORUS
    {
        { "RATE", 1,  50, "0.1Hz" },
        { "DEPTH", 0, 100, "%" },
        { "MIX",  0, 100, "%" }
    },
    // DELAY
    {
        { "TIME", 20, 600, "ms" },
        { "FDBK", 0,  95, "%" },
        { "MIX",  0, 100, "%" }
    },
    // REVERB
    {
        { "SIZE", 0, 100, "%" },
        { "DECAY", 0, 95, "%" },
        { "MIX",  0, 100, "%" }
    }
};

// Live values, written by the UI thread and read by bassTask. Bumped through
// bassFxRevision (same pattern as bassEqRevision) so the task can refresh its
// derived coefficients without touching the shared struct mid-update.
static volatile int16_t bassFxParams[BASS_FX_COUNT][BASS_FX_PARAMS_PER_EFFECT] =
{
    { 0, 0, 0 },
    { 3, 50, 0 },    // DRIVE
    { 6, 50, 0 },    // FUZZ
    { 8, 40, 40 },   // CHORUS
    { 60, 35, 35 },  // DELAY
    { 60, 40, 30 },  // REVERB
};

static volatile uint32_t bassFxRevision = 0;

// ----------------EFFECT PRESETS (MODELS)----------------
// Every effect slot has a chip in the FX panel header that cycles through named
// voicings, the same way REVERB picks ROOM/PLATE/HALL/SPRING. Picking a preset
// writes its parameter values straight into bassFxParams, so a preset is just a
// named row of the same three controls the sliders edit. REVERB additionally
// uses its model index as an "output tap set": shorter taps for ROOM, long
// sparse taps for HALL, metallic echoes for SPRING.

#define BASS_FX_MODEL_COUNT 4
struct BassFxModel
{
    const char* name;
    int16_t     params[BASS_FX_PARAMS_PER_EFFECT];
};

// Indexed [effect][model]. CLEAN has an empty row: its left panel is the EQ and
// it has no chip.
static const BassFxModel bassFxModels[BASS_FX_COUNT][BASS_FX_MODEL_COUNT] =
{
    // CLEAN: no presets, its left panel is the EQ.
    {
        { "", { 0, 0, 0 } },
        { "", { 0, 0, 0 } },
        { "", { 0, 0, 0 } },
        { "", { 0, 0, 0 } }
    },
    // DRIVE: gain x1..8, tone %, level dB
    {
        { "WARM",    { 2, 25,  0 } },
        { "CLASSIC", { 4, 50, -2 } },
        { "GRIND",   { 6, 75, -4 } },
        { "SCOOP",   { 8, 90, -6 } }
    },
    // FUZZ: gain x1..12, bias %, level dB
    {
        { "FUZZ FACE", { 4,  20, -3 } },
        { "MUFF",      { 8,  50, -5 } },
        { "OCTAVE",    { 10, 75, -7 } },
        { "GATED",     { 12, 95, -9 } }
    },
    // CHORUS: rate 0.1 Hz, depth %, mix %
    {
        { "SUBTLE",  {  4,  20, 25 } },
        { "CLASSIC", {  8,  40, 40 } },
        { "SWIRL",   { 18,  70, 55 } },
        { "SEASICK", { 40, 100, 70 } }
    },
    // DELAY: time ms, feedback %, mix %
    {
        { "SLAP",    {  80, 15, 25 } },
        { "TAPE",    { 250, 40, 35 } },
        { "DUB",     { 420, 70, 45 } },
        { "RUNAWAY", { 600, 92, 55 } }
    },
    // REVERB: size %, decay %, mix %
    {
        { "ROOM",   { 30, 35, 25 } },
        { "PLATE",  { 60, 40, 30 } },
        { "HALL",   { 85, 60, 40 } },
        { "SPRING", { 45, 88, 50 } }
    }
};

// Selected model per effect slot, persisted so switching effects keeps each
// slot's last voicing. Index into bassFxModels[effect].
static volatile uint8_t bassFxModel[BASS_FX_COUNT] = { 0, 1, 1, 1, 1, 1 };

// Name list for the web UI and the null-terminated check in the chip drawing.
static const char* bassFxModelName(uint8_t effect, uint8_t model)
{
    if (effect >= BASS_FX_COUNT) effect = 0;
    if (model >= BASS_FX_MODEL_COUNT) model = 0;
    return bassFxModels[effect][model].name;
}

// True when the slot has named presets (everything except CLEAN).
static bool bassFxHasModels(uint8_t effect)
{
    return effect < BASS_FX_COUNT && effect != BASS_FX_CLEAN &&
           bassFxModels[effect][0].name[0] != '\0';
}

// Index of the effect whose controls fill the left half of the BASS page.
// CLEAN means "show the EQ".
static volatile uint8_t bassSelectedSlot = BASS_FX_CLEAN;


// ----------------WEB UI----------------

const char WEB_UI[] PROGMEM = R"rawliteral(
<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 Navidrome Client</title><style>
:root{color-scheme:dark;font-family:system-ui,sans-serif}body{max-width:760px;margin:0 auto;padding:20px;background:#07151c;color:#eef7f8}h1{font-size:1.35rem;margin:0 0 16px}.panel{background:#102a34;border:1px solid #285362;border-radius:12px;padding:16px;margin:12px 0}.muted{color:#9bb7bd;font-size:.9rem}.title{font-size:1.25rem;margin:7px 0;overflow-wrap:anywhere}.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap}button{border:0;border-radius:8px;background:#087f8c;color:white;padding:11px 14px;font-size:1rem;cursor:pointer}button.secondary{background:#27515d}button.active{background:#b53d45}input[type=range]{accent-color:#25c7c9;width:100%}.seek{display:grid;grid-template-columns:auto 1fr auto;gap:10px;align-items:center}.eq-controls{display:grid;grid-template-columns:repeat(5,minmax(0,1fr));gap:8px;margin:10px 0;align-items:center}.eq-band{min-width:0;text-align:center;font-size:.8rem;display:flex;flex-direction:column;align-items:center}.eq-band input[type=range]{writing-mode:vertical-lr;direction:rtl;display:block;margin:8px auto;width:24px;height:180px;touch-action:none}.eq-value{font-size:.75rem}.downloads a{display:block;color:#72e1df;padding:7px 0;text-decoration:none;border-bottom:1px solid #285362}.status{display:inline-block;padding:4px 8px;border-radius:99px;background:#28515b;font-size:.8rem}
</style></head><body><h1>ESP32 Navidrome Client</h1>
<section class="panel"><div class="muted" id="source">Connecting...</div><div class="title" id="title">Loading...</div><div class="muted" id="detail"> </div><div class="row"><span class="status" id="state">READY</span><span class="muted" id="bitrate"></span></div></section>
<section class="panel"><div class="seek"><span id="current">0:00</span><input id="seek" type="range" min="0" max="0" value="0"><span id="duration">0:00</span></div><div class="row" style="margin-top:14px"><button onclick="action('prev')">Prev</button><button onclick="action('playpause')" id="play">Play</button><button onclick="action('next')">Next</button><button onclick="action('shuffle')" class="secondary">Shuffle</button><button onclick="action('record')" class="secondary" id="record">Record</button></div><div class="row" style="margin-top:12px"><span class="muted">Music</span><input id="musicVolume" type="range" min="0" max="100" value="55" onpointerdown="draggingMixer=true" onpointerup="draggingMixer=false" oninput="mixerVolume('music',this.value)"></div><div class="row"><span class="muted">Bass in</span><input id="bassVolume" type="range" min="0" max="100" value="70" onpointerdown="draggingMixer=true" onpointerup="draggingMixer=false" oninput="mixerVolume('bass',this.value)"></div><div class="row" id="bassEffects"></div><div class="muted" style="margin-top:14px" id="fxTitle">Bass EQ (dB)</div><div class="row" id="eqToggleRow"><button id="eqToggle" class="secondary" onclick="setEqEnabled(!(lastStatus&&lastStatus.bassEqEnabled!==false))">EQ ON</button><span class="muted" id="eqToggleHint">Tap to bypass the EQ (gains are kept)</span></div><div class="row" id="revModel"></div><div class="eq-controls" id="bassFxControls"></div><div class="row"><span class="muted">Output</span><input id="volume" type="range" min="0" max="21" value="5" onpointerdown="draggingMixer=true" onpointerup="draggingMixer=false" oninput="mixerVolume('output',this.value)"></div><div class="row" style="margin-top:14px"><button onclick="action('home')">Home</button><button onclick="action('back')" class="secondary">Back</button><button onclick="action('nowplaying')">Now Playing</button><button onclick="action('sd')" class="secondary">SD</button><button onclick="action('mixer')">Mixer</button><button onclick="action('mic')" class="secondary">Bass</button></div></section>
<section class="panel"><div><strong>Recorded Tracks</strong></div><div class="downloads" id="downloads"><span class="muted">Loading...</span></div></section>
<script>
const $=id=>document.getElementById(id);let dragging=false,draggingMixer=false,mixerTimers={},lastStatus=null;
function fmt(s){s=Math.max(0,Math.floor(s||0));return Math.floor(s/60)+':'+String(s%60).padStart(2,'0')}
async function action(name){await fetch('/api/action?action='+encodeURIComponent(name));refresh()}
function mixerVolume(channel,value){clearTimeout(mixerTimers[channel]);mixerTimers[channel]=setTimeout(()=>fetch('/api/action?action=mixer&channel='+channel+'&value='+value),120)}
async function refresh(){try{let r=await fetch('/api/status'),s=await r.json();lastStatus=s;$('source').textContent=s.screen+' / '+s.source;$('fwVersion').textContent=s.firmware?'Installed: v'+s.firmware:' ';$('title').textContent=s.title;$('detail').textContent=s.detail;$('state').textContent=s.state;$('bitrate').textContent=s.bitrate?s.bitrate+' kbps':'';$('current').textContent=fmt(s.current);$('duration').textContent=fmt(s.duration);$('play').textContent=s.playing?'Pause':'Play';$('record').classList.toggle('active',s.recording);$('record').textContent=s.recording?'Stop recording':'Record';if(!draggingMixer){$('musicVolume').value=s.musicVolume;$('bassVolume').value=s.bassVolume;$('volume').value=s.outputVolume;renderBassPanel(s)}fxNames.forEach((n,i)=>$('fx'+i).classList.toggle('active',s.bassEffects[i]));if(!dragging){$('seek').max=s.duration;$('seek').value=s.current} }catch(e){$('state').textContent='OFFLINE'}}
async function downloads(){let r=await fetch('/api/recordings'),items=await r.json();$('downloads').innerHTML=items.length?items.map(x=>'<a href="/download?name='+encodeURIComponent(x.name)+'">'+x.name+' ('+x.size+' bytes)</a>').join(''):'<span class="muted">No recordings yet</span>'}
const fxNames=['CLEAN','DRIVE','FUZZ','CHORUS','DELAY','REVERB'];const fxColours=['#2e8b57','#ffa500','#e03030','#2577ff','#8b3fbf','#20c060'];
function buildEffects(){$('bassEffects').innerHTML='<span class="muted">FX (tap to toggle)</span>'+fxNames.map((n,i)=>'<button style="background:'+fxColours[i]+'" onclick="setEffect('+i+')" id="fx'+i+'">'+n+'</button>').join('')}
const eqLabels=['60 Hz','250 Hz','1 kHz','4 kHz','10 kHz'];
function buildBassEq(){$('bassFxControls').innerHTML=eqLabels.map((label,i)=>'<label class="eq-band">'+label+'<input id="eq'+i+'" type="range" min="-12" max="12" step="1" value="0"><span class="muted eq-value" id="eqValue'+i+'">0 dB</span></label>').join('');eqLabels.forEach((_,i)=>{const slider=$('eq'+i);slider.addEventListener('pointerdown',()=>draggingMixer=true);slider.addEventListener('pointerup',()=>draggingMixer=false);slider.addEventListener('input',()=>{const gain=Number(slider.value);$('eqValue'+i).textContent=(gain>0?'+':'')+gain+' dB';mixerVolume('eq'+i,gain)})})}
async function setEffect(i){await fetch('/api/action?action=mixer&channel=effect&value='+i);refresh()}
// Preset chip: every effect has its own named presets (see src/main.cpp).
async function setModel(effect,i){await fetch('/api/action?action=mixer&channel=model&effect='+effect+'&value='+i);refresh()}
// EQ bypass. The band gains stay stored on the device, so turning it back on
// restores the same curve.
async function setEqEnabled(on){await fetch('/api/action?action=mixer&channel=eqenable&value='+(on?1:0));refresh()}
// Mirrors the device: CLEAN shows the 5-band EQ, any other effect shows its own
// three sliders. Rebuilt only when the shown panel or its ranges change.
const fxSpecs={1:[['GAIN',1,8,'x'],['TONE',0,100,'%'],['LEVEL',-12,12,'dB']],2:[['GAIN',1,12,'x'],['BIAS',0,100,'%'],['LEVEL',-12,12,'dB']],3:[['RATE',1,50,'x0.1Hz'],['DEPTH',0,100,'%'],['MIX',0,100,'%']],4:[['TIME',20,600,'ms'],['FDBK',0,95,'%'],['MIX',0,100,'%']],5:[['SIZE',0,100,'%'],['DECAY',0,95,'%'],['MIX',0,100,'%']]};
let shownBass=-1;
function renderBassPanel(s){
  const sel=s.bassSelected===undefined?0:s.bassSelected;
  const eqOn=s.bassEqEnabled!==false;

  if(sel!==shownBass){
    shownBass=sel;
    const box=$('bassFxControls');
    if(sel===0){
      $('fxTitle').textContent='Bass EQ (dB)';
      buildBassEq();
    }else{
      $('fxTitle').textContent=fxNames[sel]+' controls';
      box.innerHTML=fxSpecs[sel].map((p,i)=>'<label class="eq-band">'+p[0]+'<input id="fxp'+i+'" type="range" min="'+p[1]+'" max="'+p[2]+'" step="1"><span class="muted eq-value" id="fxpValue'+i+'"></span></label>').join('');
      fxSpecs[sel].forEach((p,i)=>{
        const sl=$('fxp'+i);
        sl.addEventListener('pointerdown',()=>draggingMixer=true);
        sl.addEventListener('pointerup',()=>draggingMixer=false);
        sl.addEventListener('input',()=>{
          const v=Number(sl.value);
          $('fxpValue'+i).textContent=(v>0&&p[1]<0?'+':'')+v+p[3];
          mixerVolume('fx'+sel+i,v);
        });
      });
    }
  }

  // Live values for whichever panel is showing.
  if(sel===0){
    s.bassEq.forEach((gain,i)=>{const e=$('eq'+i);if(e){e.value=gain;$('eqValue'+i).textContent=(gain>0?'+':'')+gain+' dB'}});
  }else{
    fxSpecs[sel].forEach((p,i)=>{
      const e=$('fxp'+i);
      if(e){const v=s.bassFx[sel][i];e.value=v;$('fxpValue'+i).textContent=(v>0&&p[1]<0?'+':'')+v+p[3]}
    });
  }

  // The preset list is drawn for whichever effect is selected (CLEAN has none).
  // Presets are per effect: models[sel] is that slot's name list and
  // modelSel[sel] the chosen index, mirroring the chip on the device.
  const chip=$('revModel');
  if(chip){
    const names=(s.models&&s.models[sel])||[];
    const active=(s.modelSel&&s.modelSel[sel])||0;
    chip.innerHTML=(sel!==0&&names.length&&names[0])?'<span class="muted">Preset</span>'+names.map((n,i)=>'<button class="secondary'+(i===active?' active':'')+'" onclick="setModel('+sel+','+i+')">'+n+'</button>').join(''):'';
  }

  // EQ on/off chip, mirroring the device: shown only while CLEAN is selected.
  const eqChip=$('eqToggle');
  if(eqChip){
    eqChip.style.display=(sel===0)?'inline-block':'none';
    eqChip.textContent=eqOn?'EQ ON':'EQ OFF';
    eqChip.style.background=eqOn?'#087f8c':'#27515d';
    $('eqToggleHint').textContent=eqOn?'Tap to bypass the EQ (gains are kept)':'EQ bypassed - gains are kept';
  }
  const eqBox=$('bassFxControls');
  if(eqBox) eqBox.style.opacity=(sel===0&&!eqOn)?0.45:1;
}

$('seek').addEventListener('pointerdown',()=>dragging=true);$('seek').addEventListener('pointerup',()=>{dragging=false;fetch('/api/action?action=seek&value='+$('seek').value);refresh()});buildEffects();buildBassEq();setInterval(refresh,1000);setInterval(downloads,5000);refresh();downloads();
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
    JsonArray enabledEffects = json["bassEffects"].to<JsonArray>();
    for (uint8_t slot = 0; slot < BASS_FX_COUNT; slot++)
        enabledEffects.add(slot == BASS_FX_CLEAN
            ? bassEffectsEnabled == 0
            : (bassEffectsEnabled & (1U << slot)) != 0);
    for (uint8_t band = 0; band < BASS_EQ_BANDS; band++)
        json["bassEq"][band] = (int)bassEqGainDb[band];
    json["bassEqEnabled"] = bassEqEnabled;

    // Per-effect controls: bassFx[effect][param], plus which slot the device
    // page is currently editing so the web UI can mirror it.
    JsonArray fx = json["bassFx"].to<JsonArray>();
    for (uint8_t effect = 0; effect < BASS_FX_COUNT; effect++)
    {
        JsonArray params = fx.add<JsonArray>();
        for (uint8_t param = 0; param < BASS_FX_PARAMS_PER_EFFECT; param++)
            params.add((int)bassFxParams[effect][param]);
    }
    json["bassSelected"] = bassSelectedSlot;

    // Presets per effect slot so the web UI can render the same chip the device
    // shows. models[effect] is the name list, modelSel[effect] the chosen one.
    JsonArray modelNames = json["models"].to<JsonArray>();
    JsonArray modelSel = json["modelSel"].to<JsonArray>();
    for (uint8_t effect = 0; effect < BASS_FX_COUNT; effect++)
    {
        JsonArray names = modelNames.add<JsonArray>();
        for (uint8_t model = 0; model < BASS_FX_MODEL_COUNT; model++)
            names.add(bassFxModelName(effect, model));
        modelSel.add((int)bassFxModel[effect]);
    }
    json["current"] = audio.getAudioCurrentTime();
    json["duration"] = audio.getAudioFileDuration();
    json["bitrate"] = nowPlayingBitrate;
    json["firmware"] = FIRMWARE_VERSION;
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
            if (value >= 0 && value < BASS_FX_COUNT)
            {
                setBassEffect((uint8_t)value);
                fader = -2;   // no mixer redraw needed
            }
        }
        else if (channel.length() == 4 && channel.startsWith("fx") &&
                 channel[2] >= '0' && channel[2] < '0' + BASS_FX_COUNT &&
                 channel[3] >= '0' && channel[3] < '0' + BASS_FX_PARAMS_PER_EFFECT)
        {
            // fx<effect><param>, e.g. fx41 = DELAY feedback
            uint8_t effect = (uint8_t)(channel[2] - '0');
            uint8_t param  = (uint8_t)(channel[3] - '0');
            if (setBassFxParam(effect, param, value)) fader = -4;
        }
        else if (channel.length() == 4 && channel.startsWith("sel") &&
                 channel[3] >= '0' && channel[3] < '0' + BASS_FX_COUNT)
        {
            bassSelectedSlot = (uint8_t)(channel[3] - '0');
            fader = -5;
        }
        else if (channel == "model" && webServer.hasArg("effect"))
        {
            // Preset chip: channel=model&effect=<slot>&value=<model index>.
            uint8_t effect = (uint8_t)webServer.arg("effect").toInt();
            if (setBassFxModel(effect, (uint8_t)constrain(value, 0, BASS_FX_MODEL_COUNT - 1)))
                fader = -6;
        }
        else if (channel == "eqenable")
        {
            // EQ on/off: any non-zero value turns it on.
            if ((value != 0) != bassEqEnabled) toggleBassEq();
            fader = -7;
        }
        else if (channel.length() == 3 && channel.startsWith("eq") &&
                 channel[2] >= '0' && channel[2] < '0' + BASS_EQ_BANDS)
        {
            uint8_t band = (uint8_t)(channel[2] - '0');
            if (setBassEqGain(band, value)) fader = -3;
        }
        else if (channel == "output")
        {
            mixerOutputVolume = constrain(value, 0, 21);
            fader = 2;
        }

        if (currentScreen == SCREEN_MIXER && fader >= 0)
            redrawMixerFader(fader);
        else if (currentScreen == SCREEN_MIC && fader == -6)
            drawBassFxPanel();
        else if (currentScreen == SCREEN_MIC && fader == -2)
        {
            drawBassEffectButtons();
            drawBassLeftPanel();
        }
        else if (currentScreen == SCREEN_MIC && fader == -7)
            drawBassEq();        // chip + sliders, incl. the dimmed state
        else if (currentScreen == SCREEN_MIC && fader == -3)
            drawBassEq();
        else if (currentScreen == SCREEN_MIC && fader == -4)
        {
            uint8_t effect = (uint8_t)(channel[2] - '0');
            uint8_t param  = (uint8_t)(channel[3] - '0');
            drawBassFxSlider(effect, param);
        }
        else if (currentScreen == SCREEN_MIC && fader == -5)
            drawBassLeftPanel();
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

// ----------------OTA UPDATE (ArduinoOTA)----------------
//
// Uploads use the ArduinoOTA protocol (the same setup as the Radio Alarm Clock
// project), driven from PlatformIO:
//
//     pio run -e esp32-s3-ota -t upload
//
// espota streams the image over its own TCP connection, so nothing goes
// through WebServer's request-body parser. The HTTP /update endpoint was
// removed: WebServer's multipart parser drops the socket during a
// firmware-sized upload, and the raw-body hook goes through the same handler
// path. ArduinoOTA.handle() also reboots into the new image cleanly.

static bool otaStarted = false;

void startOTA()
{
    if (otaStarted) return;

    ArduinoOTA.setHostname(OTA_HOSTNAME);
    // Default (no password) keeps `pio run -t upload` working without prompts on
    // a trusted LAN. Set a password here to require one for espota as well.

    ArduinoOTA.onStart([]() {
        Serial.println();
        Serial.println("[OTA] Update starting");
        // Flash writes stall the audio I2S writes, so take the decoder offline
        // for the duration. Note onEnd/onError run inside ArduinoOTA.handle()
        // on the loop task: restart the stream from there, never from the
        // Updater's own task.
        if (audio.isRunning()) audio.stopSong();
        stopRecording();
    });

    ArduinoOTA.onEnd([]() {
        Serial.println("\n[OTA] Update finished");
    });

    ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
        static uint8_t lastPercent = 0;
        uint8_t percent = total ? (uint8_t)(progress * 100 / total) : 0;
        if (percent != lastPercent)
        {
            lastPercent = percent;
            Serial.printf("[OTA] %3u%%\r", percent);
        }
    });

    ArduinoOTA.onError([](ota_error_t error) {
        Serial.printf("\n[OTA] Error[%u]: ", error);
        if (error == OTA_AUTH_ERROR) Serial.println("Auth Failed");
        else if (error == OTA_BEGIN_ERROR) Serial.println("Begin Failed");
        else if (error == OTA_CONNECT_ERROR) Serial.println("Connect Failed");
        else if (error == OTA_RECEIVE_ERROR) Serial.println("Receive Failed");
        else if (error == OTA_END_ERROR) Serial.println("End Failed");
        else Serial.println("Unknown");
    });

    ArduinoOTA.begin();
    otaStarted = true;

    Serial.printf("[OTA] Ready at %s.local (%s), port 3232\n",
                  OTA_HOSTNAME, WiFi.localIP().toString().c_str());
}

void handleOTA()
{
    if (!otaStarted)
    {
        if (WiFi.status() != WL_CONNECTED) return;
        startOTA();
    }

    ArduinoOTA.handle();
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
    Serial.print(WiFi.localIP());
    Serial.println("/");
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
// BASS MODULE  (PCM1808 ADC -> EQ + independent effects)
// ============================================================

// The PCM1808 puts out 24-bit data in a 32-bit I2S frame (MSB aligned, with
// the top data bit delayed by one BCK after LRCK). We therefore read 32-bit
// words and derive the fundamental from the top 16 bits.

static int16_t bassReadBuf[BASS_AUDIO_BUFFER * 2 * 2];  // stereo, 32-bit words in
// Effect delay lines live in PSRAM: together they are ~110 KB, which would
// otherwise crowd out the decoder buffers in internal DRAM. They are filled
// and drained by bassTask only, so the slower access does not matter.
static int32_t* bassChorusBuffer = nullptr;   // 50 ms at 41 kHz: chorus depth
static int32_t* bassDelayBuffer  = nullptr;   // 600 ms at 41 kHz: max TIME setting
#define BASS_CHORUS_SAMPLES 2048
#define BASS_DELAY_SAMPLES  24576
// --- reverb network ---------------------------------------------------------
// Shared by every model: four parallel feedback combs feed two series all-passes
// (a Schroeder/Freeverb skeleton), which is what makes ROOM/HALL/PLATE/SPRING
// actually sound different rather than just being a label. The model picks the
// comb tap set, the all-pass lengths and how much the input is pre-diffused.
#define BASS_COMBS      4
#define BASS_ALLPASSES  2
static int32_t* bassCombBuffer[BASS_COMBS] = { nullptr, nullptr, nullptr, nullptr };
static int32_t* bassAllPassBuffer[BASS_ALLPASSES] = { nullptr, nullptr };
static int     bassCombPos[BASS_COMBS] = { 0, 0, 0, 0 };
static int     bassAllPassPos[BASS_ALLPASSES] = { 0, 0 };
static uint8_t bassCombActive = 0;
static uint8_t bassAllPassActive = 0;
// Model the network was last rebuilt for, and whether it is running at all.
static uint8_t bassReverbBuilt = 0xFF;
static uint8_t bassReverbModelActive = 0xFF;

bool initBassEffectBuffers()
{
    bassChorusBuffer = (int32_t*)ps_malloc(BASS_CHORUS_SAMPLES * sizeof(int32_t));
    bassDelayBuffer  = (int32_t*)ps_malloc(BASS_DELAY_SAMPLES * sizeof(int32_t));

    if (!bassChorusBuffer || !bassDelayBuffer)
    {
        Serial.println("[BASS] Effect buffer allocation FAILED");
        return false;
    }

    memset(bassChorusBuffer, 0, BASS_CHORUS_SAMPLES * sizeof(int32_t));
    memset(bassDelayBuffer,  0, BASS_DELAY_SAMPLES  * sizeof(int32_t));

    Serial.printf("[BASS] Effect buffers: %u KB in PSRAM\n",
                  (unsigned)((BASS_CHORUS_SAMPLES + BASS_DELAY_SAMPLES) *
                             sizeof(int32_t) / 1024));
    return true;
}

// Per-model tap sets. Only the first BASS_COMBS / BASS_ALLPASSES entries of
// each row are used, so a model can run fewer (or more) stages than its
// neighbours. Lengths are in samples at BASS_SAMPLE_RATE; the reverb stage
// clamps them to whatever buffer it could allocate.
struct BassReverbModelSpec
{
    uint16_t comb[BASS_COMBS];
    uint16_t allPass[BASS_ALLPASSES];
    uint8_t  combCount;
    uint8_t  allPassCount;
};

static const BassReverbModelSpec bassReverbTapSets[BASS_FX_MODEL_COUNT] =
{
    // 0 ROOM  : short, dense taps. Small and close.
    {{ 1200, 1380, 1600, 1850 }, { 450, 700 }, 4, 2 },
    // 1 PLATE : mid-length, near-even spacing -> smooth bright tail.
    {{ 1950, 2100, 2260, 2420 }, { 620, 900 }, 4, 2 },
    // 2 HALL  : long taps for a wide, slow tail.
    {{ 3200, 3600, 4100, 4700 }, { 900, 1300 }, 4, 2 },
    // 3 SPRING: sparse, unequal taps ring metallically.
    {{ 2400, 2650, 3150, 3550 }, { 260, 420 }, 4, 2 },
};

// Grow each comb / all-pass buffer once and align the tap sets for `model`.
// Called from bassTask when the model changes, never while running.
static void bassReverbRebuildNetwork(uint8_t model)
{
    if (model >= BASS_FX_MODEL_COUNT) model = 0;
    const BassReverbModelSpec& spec = bassReverbTapSets[model];

    uint8_t combCount = min((uint8_t)BASS_COMBS, spec.combCount);
    uint8_t allPassCount = min((uint8_t)BASS_ALLPASSES, spec.allPassCount);

    auto ensure = [](int32_t*& buffer, uint16_t length) -> bool
    {
        if (buffer != nullptr) return true;      // already grown; reused
        buffer = (int32_t*)ps_malloc(length * sizeof(int32_t));
        if (buffer == nullptr) return false;
        memset(buffer, 0, length * sizeof(int32_t));
        return true;
    };

    bool ok = true;
    for (uint8_t index = 0; index < combCount; index++)
        ok = ensure(bassCombBuffer[index], spec.comb[index]) && ok;
    for (uint8_t index = 0; index < allPassCount; index++)
        ok = ensure(bassAllPassBuffer[index], spec.allPass[index]) && ok;

    if (!ok)
    {
        bassCombActive = 0;
        bassAllPassActive = 0;
        bassReverbModelActive = 0xFF;
        Serial.printf("[BASS] Reverb model %s: PSRAM allocation FAILED\n",
                      bassFxModelName(BASS_FX_REVERB, model));
        return;
    }

    // A new voicing starts from silence so the old tail is not spliced in.
    for (uint8_t index = 0; index < combCount; index++)
        memset(bassCombBuffer[index], 0, spec.comb[index] * sizeof(int32_t));
    for (uint8_t index = 0; index < allPassCount; index++)
        memset(bassAllPassBuffer[index], 0, spec.allPass[index] * sizeof(int32_t));

    bassCombActive = combCount;
    bassAllPassActive = allPassCount;
    bassReverbModelActive = model;

    Serial.printf("[BASS] Reverb model: %s (%u combs, %u all-pass)\n",
                  bassFxModelName(BASS_FX_REVERB, model), combCount, allPassCount);
}

static int    bassChorusPos = 0;
static int    bassDelayPos  = 0;

// --- per-effect parameters --------------------------------------------------
// Each effect owns up to three controls, edited on the left half of the BASS
// page while that effect's button is selected. Values are plain integers with
// an explicit range so the UI and the DSP agree on the mapping.
//
//  DRIVE  : gain x1..x8, tone = low-pass blend 0..100%, level -12..+12 dB
//  FUZZ   : gain x1..x12, bias 0..100% (asymmetry), level -12..+12 dB
//  CHORUS : rate 0.1..5.0 Hz, depth 0..100%, mix 0..100%
//  DELAY  : time 20..600 ms, feedback 0..95%, mix 0..100%
//  REVERB : size 0..100%, decay 0..95%, mix 0..100%
//
// Every slot also has named presets (see bassFxModels) that write all three
// parameters at once, so switching a preset retunes the slot in one step.


bool setBassFxParam(uint8_t effect, uint8_t param, int value)
{
    if (effect >= BASS_FX_COUNT || param >= BASS_FX_PARAMS_PER_EFFECT) return false;
    if (effect == BASS_FX_CLEAN) return false;

    const BassFxParamSpec& spec = bassFxParamSpecs[effect][param];
    int16_t bounded = (int16_t)constrain(value, spec.minValue, spec.maxValue);
    if (bassFxParams[effect][param] == bounded) return false;

    bassFxParams[effect][param] = bounded;
    __sync_synchronize();
    bassFxRevision++;
    return true;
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
    // The PCM1808 needs a system clock at 256 times the sample rate.
    // Drive it on the SCK pin we wired to GPIO21 and use the APLL so the
    // master clock is exact and inaudibly jittered.
    cfg.pin_mck        = BASS_I2S_SCK;
    cfg.use_apll       = true;
    cfg.fixed_mclk     = BASS_SAMPLE_RATE * 256;
    // Three DMA buffers provide a modest scheduling cushion.
    cfg.buffer_count   = 3;
    cfg.buffer_size    = BASS_LATENCY_FRAMES * 2 * sizeof(int32_t);   // 208 bytes

    if (!bassI2s.begin(cfg))
    {
        // Do NOT continue on failure: the driver is left uninitialised and
        // any later use would fault, which would crash setup() and boot-loop.
        Serial.println("[BASS] PCM1808 I2S init FAILED - bass input disabled");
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

// --- delay line helper ------------------------------------------------------
// Fractional read with linear interpolation, so delay time can change in 1 ms
// steps instead of jumping between whole samples. The tap distance is clamped
// to the buffer so a long delay setting can never wrap onto live audio.
static inline int32_t bassDelayRead(const int32_t* buffer, int size,
                                    int writePos, float delaySamples)
{
    if (delaySamples < 1.0f) delaySamples = 1.0f;
    if (delaySamples > (float)(size - 2)) delaySamples = (float)(size - 2);

    float readPos = (float)writePos - delaySamples;
    while (readPos < 0.0f) readPos += (float)size;
    while (readPos >= (float)size) readPos -= (float)size;

    int i0 = (int)readPos;
    float frac = readPos - (float)i0;

    // Guard the bounds explicitly rather than relying on the wrap arithmetic.
    if (i0 < 0) i0 = 0;
    if (i0 >= size) i0 = size - 1;
    int i1 = i0 + 1;
    if (i1 >= size) i1 = 0;

    return (int32_t)((float)buffer[i0] +
                     ((float)buffer[i1] - (float)buffer[i0]) * frac);
}

static inline int32_t bassSaturate(int32_t sample)
{
    if (sample > 32767) return 32767;
    if (sample < -32768) return -32768;
    return sample;
}

// Values read once per block by bassTask, so one block is processed with a
// consistent set of parameters.
struct BassFxRuntime
{
    bool    drive, fuzz, chorus, delay, reverb;
    int16_t driveGain, driveTone, driveLevel;
    int16_t fuzzGain, fuzzBias, fuzzLevel;
    int16_t chorusRate, chorusDepth, chorusMix;
    int16_t delayMs, delayFeedback, delayMix;
    int16_t reverbSize, reverbDecay, reverbMix;
    uint8_t reverbModel;        // REVERB slot's preset index (tap set)
};

static void bassFxLoadRuntime(BassFxRuntime& rt, uint8_t enabled)
{
    rt.drive  = (enabled & (1U << BASS_FX_DRIVE))  != 0;
    rt.fuzz   = (enabled & (1U << BASS_FX_FUZZ))   != 0;
    rt.chorus = (enabled & (1U << BASS_FX_CHORUS)) != 0;
    rt.delay  = (enabled & (1U << BASS_FX_DELAY))  != 0;
    rt.reverb = (enabled & (1U << BASS_FX_REVERB)) != 0;

    rt.driveGain  = bassFxParams[BASS_FX_DRIVE][BASS_FX_PARAM_A];
    rt.driveTone  = bassFxParams[BASS_FX_DRIVE][BASS_FX_PARAM_B];
    rt.driveLevel = bassFxParams[BASS_FX_DRIVE][BASS_FX_PARAM_C];
    rt.fuzzGain   = bassFxParams[BASS_FX_FUZZ][BASS_FX_PARAM_A];
    rt.fuzzBias   = bassFxParams[BASS_FX_FUZZ][BASS_FX_PARAM_B];
    rt.fuzzLevel  = bassFxParams[BASS_FX_FUZZ][BASS_FX_PARAM_C];
    rt.chorusRate = bassFxParams[BASS_FX_CHORUS][BASS_FX_PARAM_A];
    rt.chorusDepth = bassFxParams[BASS_FX_CHORUS][BASS_FX_PARAM_B];
    rt.chorusMix  = bassFxParams[BASS_FX_CHORUS][BASS_FX_PARAM_C];
    rt.delayMs    = bassFxParams[BASS_FX_DELAY][BASS_FX_PARAM_A];
    rt.delayFeedback = bassFxParams[BASS_FX_DELAY][BASS_FX_PARAM_B];
    rt.delayMix   = bassFxParams[BASS_FX_DELAY][BASS_FX_PARAM_C];
    rt.reverbSize = bassFxParams[BASS_FX_REVERB][BASS_FX_PARAM_A];
    rt.reverbDecay = bassFxParams[BASS_FX_REVERB][BASS_FX_PARAM_B];
    rt.reverbMix  = bassFxParams[BASS_FX_REVERB][BASS_FX_PARAM_C];

    uint8_t model = bassFxModel[BASS_FX_REVERB];
    if (model >= BASS_FX_MODEL_COUNT) model = 0;
    rt.reverbModel = model;
}

// Scratch state shared by the effects. Only bassTask touches these.
static float bassChorusPhase = 0.0f;
static int32_t bassDriveLp = 0;
static int32_t bassDriveToneLp = 0;

// ============================================================
// BASS CROSSOVER
// ============================================================
// The EQ shapes the whole bass signal, but DRIVE and FUZZ should only see the
// low end -- distorting full-range input just turns the top strings into mush.
// A one-pole low-pass at BASS_DRIVE_CROSSOVER_HZ runs in parallel with the
// clean path; the distortion stages process only the isolated low band and the
// shortfall above the crossover is added back afterwards.

static const float BASS_DRIVE_CROSSOVER_HZ = 250.0f;

static inline int32_t bassCrossoverSplit(int32_t input, float alpha,
                                         int32_t& lowState)
{
    // Returns the low band; the caller recovers the high band as input - low.
    lowState += (int32_t)(((float)input - (float)lowState) * alpha);
    return lowState;
}

// --- one block of effect processing ---------------------------------------
static inline int32_t bassEffectsSample(int32_t in, const BassFxRuntime& rt,
                                        float crossoverAlpha, int32_t& lowState,
                                        int32_t& driveToneState)
{
    int32_t sample = in;

    // Without PSRAM buffers the time-based effects cannot run; pass the signal
    // through instead of dereferencing null.
    bool timeEffectsReady = bassChorusBuffer && bassDelayBuffer;
    bool reverbReady = timeEffectsReady && bassCombActive > 0 &&
                       bassAllPassActive > 0;

    if (rt.drive || rt.fuzz)
    {
        int32_t low = bassCrossoverSplit(sample, crossoverAlpha, lowState);
        int32_t distortionInput = low;
        if (rt.drive)
        {
            // Soft saturation with a presence-preserving level trim.
            int32_t gain = rt.driveGain;
            int32_t driven = distortionInput * gain;
            if (driven > 22000) driven = 22000;
            if (driven < -22000) driven = -22000;
            distortionInput = driven * 3 / 2;
        }

        if (rt.fuzz)
        {
            // Asymmetric clipping: positive/negative halves clip at different
            // levels, which is what gives fuzz its octave-up flavour.
            int32_t gain = rt.fuzzGain;
            int32_t driven = distortionInput * gain / 2;
            int32_t positiveCeiling = 20000 + (rt.fuzzBias * 70);
            int32_t negativeCeiling = 24000 - (rt.fuzzBias * 90);
            if (negativeCeiling < 2000) negativeCeiling = 2000;
            if (driven > positiveCeiling) driven = positiveCeiling;
            if (driven < -negativeCeiling) driven = -negativeCeiling;
            distortionInput = driven * 2;
        }

        // Level in dB, then the untouched upper band is added back on top.
        int32_t level = distortionInput + (sample - low);

        // TONE: a one-pole low-pass on the distorted signal. 0% is fully open,
        // 100% rolls the top off to ~700 Hz, which is where the grind lives.
        if (rt.drive && rt.driveTone > 0)
        {
            float cutoff = 12000.0f - (rt.driveTone * 113.0f);
            if (cutoff < 700.0f) cutoff = 700.0f;
            float toneAlpha = 1.0f - expf(-2.0f * PI * cutoff / BASS_SAMPLE_RATE);
            level = bassCrossoverSplit(level, toneAlpha, driveToneState);
        }

        if (rt.driveLevel != 0)
        {
            float scale = powf(10.0f, rt.driveLevel / 20.0f);
            level = (int32_t)((float)level * scale);
        }
        if (rt.fuzzLevel != 0)
        {
            float scale = powf(10.0f, rt.fuzzLevel / 20.0f);
            level = (int32_t)((float)level * scale);
        }

        sample = bassSaturate(level);
    }

    if (rt.chorus && timeEffectsReady)
    {
        // Modulated tap through a short delay buffer. Depth sets how far the tap
        // moves, rate how fast; mix blends against the dry signal.
        static const int chorusSize = BASS_CHORUS_SAMPLES;
        bassChorusBuffer[bassChorusPos] = sample;
        bassChorusPos = (bassChorusPos + 1) % chorusSize;

        float rateHz = rt.chorusRate / 10.0f;
        bassChorusPhase += rateHz / BASS_SAMPLE_RATE;
        if (bassChorusPhase >= 1.0f) bassChorusPhase -= 1.0f;

        float lfo = sinf(bassChorusPhase * 2.0f * PI);
        float depthSamples = (float)BASS_SAMPLE_RATE * 0.018f *
                             ((float)rt.chorusDepth / 100.0f);
        float tapDelay = 20.f + (depthSamples * (1.0f + lfo) * 0.5f);

        int32_t wet = bassDelayRead(bassChorusBuffer, chorusSize,
                                    bassChorusPos, tapDelay);
        float mix = (float)rt.chorusMix / 100.0f;
        sample = (int32_t)((float)sample * (1.0f - mix) + (float)wet * mix);
        sample = bassSaturate(sample);
    }

    if (rt.delay && timeEffectsReady)
    {
        static const int delaySize = BASS_DELAY_SAMPLES;
        int32_t delayed = bassDelayRead(bassDelayBuffer, delaySize,
                                        bassDelayPos,
                                        (float)rt.delayMs * BASS_SAMPLE_RATE / 1000.0f);

        float feedback = (float)rt.delayFeedback / 100.0f;
        bassDelayBuffer[bassDelayPos] = bassSaturate(
            sample + (int32_t)((float)delayed * feedback));
        bassDelayPos = (bassDelayPos + 1) % delaySize;

        float mix = (float)rt.delayMix / 100.0f;
        sample = (int32_t)((float)sample + (float)delayed * mix);
        sample = bassSaturate(sample);
    }

    if (rt.reverb && reverbReady && bassReverbModelActive == rt.reverbModel)
    {
        // Parallel feedback combs -> series all-passes, i.e. the classic
        // Schroeder tail. The model chose the tap lengths in
        // bassReverbRebuildNetwork(); SIZE scales those lengths at read time
        // (like moving the mic in the room) and DECAY sets the feedback.
        const BassReverbModelSpec& model = bassReverbTapSets[rt.reverbModel];
        const float mix = (float)rt.reverbMix / 100.0f;

        if (mix > 0.0f)
        {
            // 0.30..0.94 feedback: a short slap for low decay, a long ring for
            // high decay. Kept below 1.0 so the tail never runs away.
            const float decay = 0.30f + (float)rt.reverbDecay * 0.0064f;
            // 1.0..2.0: SIZE doubles every tap, i.e. a bigger room.
            const float scale = 1.0f + (float)rt.reverbSize / 100.0f;

            int32_t combSum = 0;
            for (uint8_t index = 0; index < bassCombActive; index++)
            {
                const int length = (int)model.comb[index];
                float tapSamples = (float)length * scale;
                if (tapSamples > (float)(length - 2)) tapSamples = (float)(length - 2);
                if (tapSamples < 8.0f) tapSamples = 8.0f;

                int32_t delayed = bassDelayRead(bassCombBuffer[index], length,
                                                bassCombPos[index], tapSamples);
                bassCombBuffer[index][bassCombPos[index]] = bassSaturate(
                    sample + (int32_t)((float)delayed * decay));
                bassCombPos[index] = (bassCombPos[index] + 1) % length;
                combSum += delayed;
            }
            combSum /= (int32_t)bassCombActive;

            // All-pass stages smear the comb echoes into a diffuse tail. They
            // pass the whole signal (combSum - g*d) back into the loop.
            int32_t diffused = combSum;
            for (uint8_t index = 0; index < bassAllPassActive; index++)
            {
                const int length = (int)model.allPass[index];
                int32_t delayed = bassDelayRead(bassAllPassBuffer[index], length,
                                                bassAllPassPos[index],
                                                (float)length * 0.5f);
                const int32_t g = 2500;                     // ~0.61 in Q12
                int32_t out = delayed - ((diffused * g) >> 12);
                bassAllPassBuffer[index][bassAllPassPos[index]] = bassSaturate(
                    diffused + ((delayed * g) >> 12));
                bassAllPassPos[index] = (bassAllPassPos[index] + 1) % length;
                diffused = out;
            }

            sample = (int32_t)((float)sample + (float)diffused * mix);
            sample = bassSaturate(sample);
        }
    }

    return bassSaturate(sample);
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

// --- five-band low-latency graphic EQ --------------------------------------
struct BassEqCoefficients
{
    float b0, b1, b2, a1, a2;
};

struct BassEqState
{
    float x1, x2, y1, y2;
};

static BassEqCoefficients bassEqCoefficients[BASS_EQ_BANDS] = {};
static BassEqState bassEqStates[BASS_EQ_BANDS] = {};
static int8_t bassEqActiveGainDb[BASS_EQ_BANDS] = {};

static void bassEqUpdateCoefficients(const int8_t* gains)
{
    const float q = 1.0f;

    for (uint8_t band = 0; band < BASS_EQ_BANDS; band++)
    {
        bassEqActiveGainDb[band] = gains[band];
        bassEqStates[band] = {};

        if (gains[band] == 0)
        {
            bassEqCoefficients[band] = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f };
            continue;
        }

        const float a = powf(10.0f, gains[band] / 40.0f);
        const float omega = 2.0f * PI * bassEqFrequencies[band] / BASS_SAMPLE_RATE;
        const float sinOmega = sinf(omega);
        const float cosOmega = cosf(omega);
        const float alpha = sinOmega / (2.0f * q);
        const float a0 = 1.0f + alpha / a;

        bassEqCoefficients[band] = {
            (1.0f + alpha * a) / a0,
            (-2.0f * cosOmega) / a0,
            (1.0f - alpha * a) / a0,
            (-2.0f * cosOmega) / a0,
            (1.0f - alpha / a) / a0
        };
    }
}

static int32_t bassEqProcess(int32_t input)
{
    // Bypassed: return the sample untouched. The biquad states are also reset
    // so re-enabling starts from silence rather than replaying stale history.
    if (!bassEqEnabled)
    {
        for (uint8_t band = 0; band < BASS_EQ_BANDS; band++)
            bassEqStates[band] = {};
        return input;
    }

    float sample = (float)input;

    for (uint8_t band = 0; band < BASS_EQ_BANDS; band++)
    {
        if (bassEqActiveGainDb[band] == 0) continue;

        BassEqState& state = bassEqStates[band];
        const BassEqCoefficients& c = bassEqCoefficients[band];
        float output = c.b0 * sample + c.b1 * state.x1 + c.b2 * state.x2
                     - c.a1 * state.y1 - c.a2 * state.y2;
        state.x2 = state.x1;
        state.x1 = sample;
        state.y2 = state.y1;
        state.y1 = output;
        sample = output;
    }

    if (sample > 32767.0f) return 32767;
    if (sample < -32768.0f) return -32768;
    return (int32_t)sample;
}

// Dedicated capture and processing task for the PCM1808. Kept separate from the
// Navidrome decoder so audio from the bass input is never mixed into the
// music stream and can be equalized/effected on its own.
//
// The 32-bit I2S frames carry 24-bit PCM1808 data. We take the top 16 bits of
// the left channel, apply EQ and the selected effect, then hand mono 16-bit
// frames to the output mixer.
void bassTask(void* parameter)
{
    const int bytesPerFrame = 2 * sizeof(int32_t);   // stereo, 32-bit slots
    const int readBytes     = BASS_LATENCY_FRAMES * bytesPerFrame;
    int16_t mono[BASS_LATENCY_FRAMES];                // batch for the mix ring
    uint32_t appliedEqRevision = 0;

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

        uint32_t revision = bassEqRevision;
        if (revision != appliedEqRevision)
        {
            int8_t gains[BASS_EQ_BANDS];
            for (uint8_t band = 0; band < BASS_EQ_BANDS; band++)
                gains[band] = bassEqGainDb[band];

            __sync_synchronize();
            if (revision == bassEqRevision)
            {
                bassEqUpdateCoefficients(gains);
                appliedEqRevision = revision;
            }
        }

        uint32_t peak = 0;
        const uint8_t effects = bassEffectsEnabled;

        // Snapshot the effect parameters once per block so every sample in the
        // block sees the same settings, even if a fader moves mid-block.
        BassFxRuntime fx;
        bassFxLoadRuntime(fx, effects);

        // Re-cutting the comb tap sets is not real-time safe, so the model is
        // only built here between blocks, never inside the sample loop.
        if (fx.reverbModel != bassReverbBuilt)
        {
            bassReverbRebuildNetwork(fx.reverbModel);
            bassReverbBuilt = fx.reverbModel;
        }

        // One-pole crossover coefficient for the low band feeding DRIVE/FUZZ.
        const float crossoverAlpha =
            1.0f - expf(-2.0f * PI * BASS_DRIVE_CROSSOVER_HZ / BASS_SAMPLE_RATE);

        for (int f = 0; f < frames; f++)
        {
            // Left channel first from the PCM1808 in I2S/Philips mode.
            // The PCM1808 sends 24-bit data MSB-aligned in a 32-bit slot, so
            // we take the top 16 bits of the left word. (w1 carries the low
            // bits of the same sample plus the right channel and is unused.)
            int32_t raw = words[f * 2] >> 16;
            int32_t equalized = bassEqProcess(raw);
            int32_t s = bassEffectsSample(equalized, fx, crossoverAlpha, bassDriveLp,
                                          bassDriveToneLp);

            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;

            int32_t level = s < 0 ? -s : s;
            if ((uint32_t)level > peak) peak = (uint32_t)level;

            mono[f] = (int16_t)s;
        }

        // Hand the whole effected block to the PCM5101 mixer in one go.
        bassMixPush(mono, frames);

        // Input level meter follows the equalized/effected monitor signal.
        mixerBassVu = min((uint32_t)100, peak / 327);

    }
}

void setBassEffect(uint8_t effect)
{
    if (effect >= BASS_FX_COUNT) return;

    if (effect == BASS_FX_CLEAN)
    {
        bassEffectsEnabled = 0;
        bassSelectedSlot = BASS_FX_CLEAN;
        Serial.println("[BASS] Effects cleared");
        return;
    }

    bassEffectsEnabled ^= (uint8_t)(1U << effect);

    // The left half of the page always edits the effect you just touched, so
    // tapping a button both toggles it and brings up its controls.
    bassSelectedSlot = effect;

    Serial.printf("[BASS] %s %s\n", bassEffectNames[effect],
                  (bassEffectsEnabled & (1U << effect)) ? "enabled" : "disabled");
}

// Select a preset for one effect slot. A preset is a named set of values for
// that slot's controls, written through setBassFxParam() so the DSP picks the
// change up at the start of its next block without any lock. REVERB also uses
// the index as its tap set (see bassReverbRebuildNetwork).
bool setBassFxModel(uint8_t effect, uint8_t model)
{
    if (!bassFxHasModels(effect)) return false;
    if (model >= BASS_FX_MODEL_COUNT) return false;
    if (bassFxModels[effect][model].name[0] == '\0') return false;

    bassFxModel[effect] = model;

    bool changed = false;
    for (uint8_t param = 0; param < BASS_FX_PARAMS_PER_EFFECT; param++)
        changed = setBassFxParam(effect, param,
                                 bassFxModels[effect][model].params[param]) || changed;

    // REVERB re-cuts its comb network for the new voicing even when the three
    // parameter values happen to match the previous preset.
    if (effect == BASS_FX_REVERB) changed = true;

    Serial.printf("[BASS] %s: %s\n", bassEffectNames[effect],
                  bassFxModelName(effect, model));
    return changed;
}

// Cycle to the next preset; used by the chip in the FX panel header.
void nextBassFxModel(uint8_t effect)
{
    if (!bassFxHasModels(effect)) return;
    uint8_t model = (uint8_t)((bassFxModel[effect] + 1) % BASS_FX_MODEL_COUNT);
    setBassFxModel(effect, model);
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
    {
        tft.fillCircle(296, 18, 4, ILI9341_RED);
    }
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

    if (homeConnectionError)
    {
        tft.setTextColor(ILI9341_RED);
        tft.setTextSize(1);
        tft.setCursor(88, 199);
        tft.print("SERVER CONNECTION FAILED");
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
// BASS PAGE  (EQ left half, effect buttons right half)
// ============================================================

// Layout constants shared by drawing and touch handling
#define BASS_PANEL_TOP     42
#define BASS_PANEL_BOTTOM  212
#define BASS_SPLIT_X       160
// Left-hand sub-panel shared by the EQ and the effect controls.
#define BASS_PANEL_LEFT_X   5
#define BASS_PANEL_LEFT_W   (BASS_SPLIT_X - 10)
#define BASS_EQ_TRACK_TOP  84
#define BASS_EQ_TRACK_BOTTOM 174
#define BASS_EQ_FIRST_CENTER 20
#define BASS_EQ_BAND_SPACING 28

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
    // Clear the whole column first. The selection ring is drawn outside the
    // button's own rect, so without this the double white outline would stay
    // behind on whichever button was selected before.
    tft.fillRect(BASS_FX_BTN_X - 3, BASS_FX_BTN_TOP - 3,
                 BASS_FX_BTN_W + 6,
                 BASS_FX_COUNT * (BASS_FX_BTN_H + BASS_FX_BTN_GAP) + 6,
                 UI_BACKGROUND);

    for (uint8_t slot = 0; slot < BASS_FX_COUNT; slot++)
    {
        int16_t y = bassEffectButtonY(slot);
        bool selected = slot == BASS_FX_CLEAN
            ? bassEffectsEnabled == 0
            : (bassEffectsEnabled & (1U << slot)) != 0;

        tft.fillRoundRect(BASS_FX_BTN_X, y, BASS_FX_BTN_W, BASS_FX_BTN_H, 5,
                          selected ? bassEffectColours[slot] : UI_PANEL);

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

// Left half: five fixed-frequency gain sliders.
void drawBassEq()
{
    tft.fillRect(BASS_PANEL_LEFT_X, BASS_PANEL_TOP, BASS_PANEL_LEFT_W,
                 BASS_PANEL_BOTTOM - BASS_PANEL_TOP, UI_BACKGROUND);
    tft.drawRoundRect(BASS_PANEL_LEFT_X, BASS_PANEL_TOP, BASS_PANEL_LEFT_W,
                      BASS_PANEL_BOTTOM - BASS_PANEL_TOP, 6, UI_PANEL_EDGE);
    tft.setTextColor(UI_MUTED);
    tft.setTextSize(1);
    tft.setCursor(BASS_PANEL_LEFT_X + 8, BASS_PANEL_TOP + 7);
    tft.print("EQ GAIN (dB)");

    drawBassEqChip();

    const int16_t zeroY = (BASS_EQ_TRACK_TOP + BASS_EQ_TRACK_BOTTOM) / 2;
    for (uint8_t band = 0; band < BASS_EQ_BANDS; band++)
    {
        const int16_t centerX = BASS_EQ_FIRST_CENTER + band * BASS_EQ_BAND_SPACING;
        int8_t gain = bassEqGainDb[band];
        int16_t knobY = zeroY - (int16_t)gain *
                        (BASS_EQ_TRACK_BOTTOM - BASS_EQ_TRACK_TOP) / 24;

        tft.setTextColor(ILI9341_WHITE);
        int16_t labelWidth = strlen(bassEqLabels[band]) * 6;
        tft.setCursor(centerX - labelWidth / 2, BASS_PANEL_TOP + 24);
        tft.print(bassEqLabels[band]);

        tft.drawFastVLine(centerX, BASS_EQ_TRACK_TOP, BASS_EQ_TRACK_BOTTOM - BASS_EQ_TRACK_TOP + 1,
                          UI_PANEL_EDGE);
        tft.drawFastHLine(centerX - 4, zeroY, 9, UI_MUTED);
        if (gain > 0)
            tft.drawFastVLine(centerX, knobY, zeroY - knobY, UI_ACCENT);
        else if (gain < 0)
            tft.drawFastVLine(centerX, zeroY, knobY - zeroY, UI_ACCENT);
        tft.fillCircle(centerX, knobY, 5, ILI9341_WHITE);

        char gainLabel[6];
        snprintf(gainLabel, sizeof(gainLabel), "%+d", gain);
        int16_t gainWidth = strlen(gainLabel) * 6;
        tft.setTextColor(gain == 0 ? UI_MUTED : ILI9341_WHITE);
        tft.setCursor(centerX - gainWidth / 2, BASS_EQ_TRACK_BOTTOM + 11);
        tft.print(gainLabel);
    }
}

int8_t bassEqBandAtX(int16_t x)
{
    for (uint8_t band = 0; band < BASS_EQ_BANDS; band++)
    {
        int16_t centerX = BASS_EQ_FIRST_CENTER + band * BASS_EQ_BAND_SPACING;
        if (x >= centerX - 12 && x <= centerX + 12) return (int8_t)band;
    }
    return -1;
}

// ---- EQ on/off chip --------------------------------------------------------
// A pill on the EQ panel's header line, mirroring the preset chips on the FX
// panels: it shows the current state and is tapped to toggle the EQ.
#define BASS_EQ_CHIP_W   46
#define BASS_EQ_CHIP_H   13
#define BASS_EQ_CHIP_Y   (BASS_PANEL_TOP + 3)

static int16_t bassEqChipX()
{
    // Right-aligned on the header line, clear of the "EQ GAIN (dB)" title.
    return BASS_PANEL_LEFT_X + BASS_PANEL_LEFT_W - 8 - BASS_EQ_CHIP_W;
}

void drawBassEqChip()
{
    const int16_t x = bassEqChipX();
    const bool on = bassEqEnabled;

    tft.fillRoundRect(x, BASS_EQ_CHIP_Y, BASS_EQ_CHIP_W, BASS_EQ_CHIP_H, 6,
                      on ? UI_ACCENT : UI_PANEL);
    tft.drawRoundRect(x, BASS_EQ_CHIP_Y, BASS_EQ_CHIP_W, BASS_EQ_CHIP_H, 6,
                      on ? ILI9341_WHITE : UI_PANEL_EDGE);

    const char* label = on ? "EQ ON" : "EQ OFF";
    tft.setTextColor(on ? ILI9341_WHITE : UI_MUTED);
    tft.setTextSize(1);
    tft.setCursor(x + (BASS_EQ_CHIP_W - (int16_t)(strlen(label) * 6)) / 2,
                  BASS_EQ_CHIP_Y + 3);
    tft.print(label);
}

bool bassEqChipAtTouch(int16_t x, int16_t y)
{
    if (bassSelectedSlot != BASS_FX_CLEAN) return false;
    if (x < bassEqChipX() || x >= bassEqChipX() + BASS_EQ_CHIP_W) return false;
    return y >= BASS_EQ_CHIP_Y && y < BASS_EQ_CHIP_Y + BASS_EQ_CHIP_H;
}

// Flip the EQ bypass. The band gains are left untouched, so switching back on
// restores exactly the curve that was set before.
bool toggleBassEq()
{
    bassEqEnabled = !bassEqEnabled;
    Serial.printf("[BASS] EQ %s\n", bassEqEnabled ? "enabled" : "bypassed");
    return bassEqEnabled;
}

bool setBassEqFromTouch(uint8_t band, int16_t y)
{
    // Confine the drag to the left panel's slider band. Touching above or below
    // it (still inside the panel) pins to the +12 / -12 dB limit rather than
    // letting a stray drag from elsewhere in the panel jump the band.
    if (y < BASS_PANEL_TOP || y >= BASS_PANEL_BOTTOM) return false;

    int16_t boundedY = constrain(y, BASS_EQ_TRACK_TOP, BASS_EQ_TRACK_BOTTOM);
    int16_t trackHeight = BASS_EQ_TRACK_BOTTOM - BASS_EQ_TRACK_TOP;
    int gainDb = ((BASS_EQ_TRACK_BOTTOM - boundedY) * 24 + trackHeight / 2) /
                 trackHeight - 12;
    if (!setBassEqGain(band, gainDb)) return false;

    drawBassEq();
    return true;
}

// ============================================================
// EFFECT PARAMETER PANEL  (left half when an effect is selected)
// ============================================================

// ---- panel geometry --------------------------------------------------------
// The left half runs from BASS_PANEL_TOP to BASS_PANEL_BOTTOM. Only the middle
// band belongs to the sliders; the header block above and the hint line below
// are off limits so nothing overlaps.

#define BASS_FX_HEADER_H     34                            // title + subtitle
#define BASS_FX_FOOTER_H     20                            // hint / OFF notice
#define BASS_FX_TRACK_ZONE_TOP    (BASS_PANEL_TOP + BASS_FX_HEADER_H)
#define BASS_FX_TRACK_ZONE_BOTTOM (BASS_PANEL_BOTTOM - BASS_FX_FOOTER_H)

// Rows are laid out from the top of that band. Each row is a track with its
// label/value line above it, so the row height covers both.
#define BASS_FX_ROW_H        32
#define BASS_FX_TRACK_H      8
#define BASS_FX_KNOB_R       6
// The knob never leaves the track: its centre is clamped by its own radius so
// the circle cannot spill past either end.
#define BASS_FX_TRACK_X      (BASS_PANEL_LEFT_X + 10 + BASS_FX_KNOB_R)
#define BASS_FX_TRACK_W      (BASS_PANEL_LEFT_W - 20 - 2 * BASS_FX_KNOB_R)

// Model chip in the FX panel header: a tappable pill on the subtitle line that
// cycles ROOM / PLATE / HALL / SPRING (or the equivalent list for the effect
// that is showing). Only REVERB has more than one model today.
#define BASS_FX_CHIP_X       (BASS_PANEL_LEFT_X + 8)
#define BASS_FX_CHIP_Y       (BASS_PANEL_TOP + 17)
#define BASS_FX_CHIP_H       13
// Effect-specific help text, shown under the sliders so the controls are not
// just anonymous numbers. REVERB's subtitle is drawn live (see
// drawBassFxModelChip) because it names the selected reverb model.
static const char* bassFxHints[BASS_FX_COUNT][2] =
{
    { "EQUALISER", "" },
    { "VALVE OVERDRIVE", "LOW BAND ONLY" },
    { "ASYMMETRIC CLIP", "OCTAVE-UP FUZZ" },
    { "SYNTH WIDTH", "LOW LFO RATE" },
    { "TAPE ECHO", "TAP = TIME DIAL" },
    { "", "SIZE + DECAY - MODEL SHAPE" },
};

// Vertical centre of a slider's track.
int16_t bassFxSliderY(uint8_t param)
{
    return BASS_FX_TRACK_ZONE_TOP + BASS_FX_ROW_H * param + 18;
}

// Rows that fit in the middle band, so the layout scales with the panel rather
// than assuming exactly three controls.
static uint8_t bassFxVisibleRows()
{
    int16_t available = BASS_FX_TRACK_ZONE_BOTTOM - BASS_FX_TRACK_ZONE_TOP;
    uint8_t rows = (uint8_t)(available / BASS_FX_ROW_H);
    if (rows > BASS_FX_PARAMS_PER_EFFECT) rows = BASS_FX_PARAMS_PER_EFFECT;
    return rows;
}

// The model chip is a pill on the header's subtitle line. Tapping it cycles
// through the selected effect's presets; the caret hints that it is tappable.
void drawBassFxModelChip(uint8_t effect)
{
    // Every slot except CLEAN has presets; the chip names the active one and is
    // tappable to cycle to the next.
    if (!bassFxHasModels(effect)) return;

    uint8_t model = bassFxModel[effect];
    if (model >= BASS_FX_MODEL_COUNT) model = 0;
    const char* name = bassFxModelName(effect, model);
    if (name[0] == '\0') return;

    const int16_t width = (int16_t)(strlen(name) * 6 + 22);

    // Wipe the subtitle line first so a shorter name leaves no stale pixels.
    tft.fillRect(BASS_FX_CHIP_X, BASS_FX_CHIP_Y,
                 BASS_PANEL_LEFT_W - 16, BASS_FX_CHIP_H, UI_BACKGROUND);

    tft.fillRoundRect(BASS_FX_CHIP_X, BASS_FX_CHIP_Y, width, BASS_FX_CHIP_H, 6, UI_PANEL);
    tft.drawRoundRect(BASS_FX_CHIP_X, BASS_FX_CHIP_Y, width, BASS_FX_CHIP_H, 6,
                      bassEffectColours[effect]);

    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(BASS_FX_CHIP_X + 6, BASS_FX_CHIP_Y + 3);
    tft.print(name);

    // Caret: "tap to cycle".
    const int16_t caretX = BASS_FX_CHIP_X + width - 9;
    const int16_t caretY = BASS_FX_CHIP_Y + BASS_FX_CHIP_H / 2;
    tft.fillTriangle(caretX - 3, caretY - 3, caretX + 3, caretY - 3, caretX, caretY + 3,
                     UI_MUTED);
}


bool bassFxModelChipAtTouch(int16_t x, int16_t y)
{
    // Only slots that have named presets answer the chip.
    if (!bassFxHasModels(bassSelectedSlot)) return false;
    if (x < BASS_FX_CHIP_X || x >= BASS_PANEL_LEFT_X + BASS_PANEL_LEFT_W - 6) return false;
    return y >= BASS_FX_CHIP_Y && y < BASS_FX_CHIP_Y + BASS_FX_CHIP_H;
}


// Maps a value to the knob centre, staying inside the track.
static int16_t bassFxKnobX(const BassFxParamSpec& spec, int16_t value)
{
    int16_t span = spec.maxValue - spec.minValue;
    if (span <= 0) return BASS_FX_TRACK_X;

    int16_t offset = (int16_t)((int32_t)(value - spec.minValue) * BASS_FX_TRACK_W / span);
    return BASS_FX_TRACK_X + constrain(offset, 0, BASS_FX_TRACK_W);
}

// Draws one fader row: label left, value right, track and knob below.
void drawBassFxSlider(uint8_t effect, uint8_t param)
{
    const BassFxParamSpec& spec = bassFxParamSpecs[effect][param];
    int16_t value = bassFxParams[effect][param];
    int16_t y = bassFxSliderY(param);
    int16_t knobX = bassFxKnobX(spec, value);
    int16_t trackTop = y - BASS_FX_TRACK_H / 2;

    // Wipe the whole row first so a redraw never leaves stale pixels behind.
    tft.fillRect(BASS_PANEL_LEFT_X + 1, y - 17,
                 BASS_PANEL_LEFT_W - 2, BASS_FX_ROW_H - 1, UI_BACKGROUND);

    // Label on the left of the line above the track.
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setCursor(BASS_PANEL_LEFT_X + 8, y - 15);
    tft.print(spec.label);

    char readout[14];
    if (spec.minValue < 0)
        snprintf(readout, sizeof(readout), "%+d%s", value, spec.unit);
    else
        snprintf(readout, sizeof(readout), "%d%s", value, spec.unit);

    int16_t readoutWidth = strlen(readout) * 6;
    int16_t readoutX = BASS_PANEL_LEFT_X + BASS_PANEL_LEFT_W - 8 - readoutWidth;
    tft.setTextColor(UI_ACCENT);
    tft.setCursor(readoutX, y - 15);
    tft.print(readout);

    // Track.
    tft.fillRect(BASS_FX_TRACK_X, trackTop, BASS_FX_TRACK_W, BASS_FX_TRACK_H, UI_PANEL);
    tft.drawRect(BASS_FX_TRACK_X, trackTop, BASS_FX_TRACK_W, BASS_FX_TRACK_H, UI_PANEL_EDGE);

    // Filled portion between the left end and the knob.
    int16_t fillW = knobX - BASS_FX_TRACK_X;
    if (fillW > 0)
        tft.fillRect(BASS_FX_TRACK_X + 1, trackTop + 1, fillW, BASS_FX_TRACK_H - 2,
                     bassEffectColours[effect]);

    tft.fillCircle(knobX, y, BASS_FX_KNOB_R, ILI9341_WHITE);
}

// Draws the left half for the selected effect. CLEAN falls through to the EQ,
// which keeps its original behaviour.
void drawBassFxPanel()
{
    uint8_t slot = bassSelectedSlot;

    tft.fillRect(BASS_PANEL_LEFT_X, BASS_PANEL_TOP, BASS_PANEL_LEFT_W,
                 BASS_PANEL_BOTTOM - BASS_PANEL_TOP, UI_BACKGROUND);
    tft.drawRect(BASS_PANEL_LEFT_X, BASS_PANEL_TOP, BASS_PANEL_LEFT_W,
                 BASS_PANEL_BOTTOM - BASS_PANEL_TOP, bassEffectColours[slot]);

    tft.setTextColor(bassEffectColours[slot]);
    tft.setTextSize(1);
    tft.setCursor(BASS_PANEL_LEFT_X + 8, BASS_PANEL_TOP + 7);
    tft.print(bassEffectNames[slot]);

    // Subtitle line: the preset chip for every slot that has presets. CLEAN
    // has none, so it keeps the plain hint text instead.
    if (bassFxHasModels(slot))
        drawBassFxModelChip(slot);
    else
    {
        tft.setTextColor(UI_MUTED);
        tft.setCursor(BASS_PANEL_LEFT_X + 8, BASS_PANEL_TOP + 19);
        tft.print(bassFxHints[slot][0]);
    }

    // Divider between the header block and the slider band.
    tft.drawFastHLine(BASS_PANEL_LEFT_X + 6, BASS_FX_TRACK_ZONE_TOP - 7,
                      BASS_PANEL_LEFT_W - 12, UI_PANEL_EDGE);

    uint8_t rows = bassFxVisibleRows();
    for (uint8_t param = 0; param < rows; param++)
        drawBassFxSlider(slot, param);

    // Footer: the OFF warning takes priority over the extra hint.
    int16_t footerY = BASS_PANEL_BOTTOM - 14;
    if (bassEffectsEnabled == 0)
    {
        tft.setTextColor(ILI9341_YELLOW);
        tft.setCursor(BASS_PANEL_LEFT_X + 8, footerY);
        tft.print("TAP BUTTON TO ENABLE");
    }
    else if (bassFxHints[slot][1][0] != '\0')
    {
        tft.setTextColor(UI_MUTED);
        tft.setCursor(BASS_PANEL_LEFT_X + 8, footerY);
        tft.print(bassFxHints[slot][1]);
    }
}

// Left half of the BASS page: the EQ for CLEAN, the effect's own controls
// otherwise.
void drawBassLeftPanel()
{
    uint8_t slot = bassSelectedSlot;

    // An effect button that is no longer enabled forfeits the left panel, so the
    // EQ comes back instead of showing dead sliders.
    bool slotActive = slot == BASS_FX_CLEAN
        ? bassEffectsEnabled == 0
        : (bassEffectsEnabled & (1U << slot)) != 0;

    if (!slotActive)
    {
        bassSelectedSlot = BASS_FX_CLEAN;
        slot = BASS_FX_CLEAN;
    }

    if (slot == BASS_FX_CLEAN) drawBassEq();
    else drawBassFxPanel();
}

// Maps a touch in the left half to a slider row, returning -1 if none.
//
// Rows split the band at their midpoints, so every point in the band belongs to
// exactly one slider and a touch can never land between rows or stray into the
// header/footer text.
int8_t bassFxParamAtTouch(int16_t x, int16_t y, uint8_t& effect)
{
    effect = bassSelectedSlot;
    if (effect == BASS_FX_CLEAN) return -1;   // EQ owns the left half

    // Only the left sub-panel, and only the slider band within it.
    if (x < BASS_PANEL_LEFT_X || x >= BASS_PANEL_LEFT_X + BASS_PANEL_LEFT_W) return -1;
    if (y < BASS_FX_TRACK_ZONE_TOP || y >= BASS_FX_TRACK_ZONE_BOTTOM) return -1;

    uint8_t rows = bassFxVisibleRows();
    for (uint8_t param = 0; param < rows; param++)
    {
        int16_t centre = bassFxSliderY(param);
        int16_t bandTop = centre - BASS_FX_ROW_H / 2;
        int16_t bandBottom = centre + BASS_FX_ROW_H / 2;

        // First row owns everything above it, last owns everything below.
        if (param == 0) bandTop = BASS_FX_TRACK_ZONE_TOP;
        if (param == rows - 1) bandBottom = BASS_FX_TRACK_ZONE_BOTTOM;

        if (y >= bandTop && y < bandBottom) return (int8_t)param;
    }
    return -1;
}

bool setBassFxFromTouch(uint8_t effect, uint8_t param, int16_t x)
{
    const BassFxParamSpec& spec = bassFxParamSpecs[effect][param];

    // Clamp to the knob's travel, not the raw track, so dragging past either end
    // pins the value at the limit instead of overshooting.
    int16_t leftEdge = bassFxKnobX(spec, spec.minValue);
    int16_t rightEdge = bassFxKnobX(spec, spec.maxValue);
    int16_t boundedX = constrain(x, leftEdge, rightEdge);

    int16_t span = spec.maxValue - spec.minValue;
    int16_t travel = rightEdge - leftEdge;
    int value = (span > 0 && travel > 0)
        ? spec.minValue + (int)((int32_t)(boundedX - leftEdge) * span / travel)
        : spec.minValue;

    if (!setBassFxParam(effect, param, value)) return false;

    drawBassFxSlider(effect, param);
    return true;
}

void drawMic()
{
    previousScreen = SCREEN_HOME;
    currentScreen = SCREEN_MIC;
    tft.fillScreen(UI_BACKGROUND);
    drawHeader("BASS");

    drawBassLeftPanel();
    drawBassEffectButtons();

    drawNavigationButtons();
}

// ----------------NAVIGATION----------------

// Bottom navigation bar: five equal buttons across the full screen width.
// Each is NAV_BTN_W wide with NAV_GAP between them, so the row spans exactly
// SCREEN_W. "NOW PLAYING" is shortened to "PLAYING" to fit the narrower cell.
#define NAV_X        4
#define NAV_Y        215
#define NAV_H        20
#define NAV_GAP      3
#define NAV_BTN_W    ((SCREEN_W - 2 * NAV_X - 4 * NAV_GAP) / 5)
#define NAV_COUNT    5
static int16_t navButtonX(uint8_t index)
{
    return NAV_X + index * (NAV_BTN_W + NAV_GAP);
}

void drawNavigationButtons()
{
    const uint16_t colours[NAV_COUNT] = { 0xA145, UI_ACCENT, UI_PANEL, 0x7BE0, 0x781F };
    const char* labels[NAV_COUNT] = { "HOME", "BACK", "MIXER", "PLAYING", "BASS" };

    tft.fillRect(0, NAV_Y - 1, SCREEN_W, NAV_H + 2, UI_BACKGROUND);

    tft.setTextSize(1);
    for (uint8_t index = 0; index < NAV_COUNT; index++)
    {
        const int16_t x = navButtonX(index);

        tft.fillRoundRect(x, NAV_Y, NAV_BTN_W, NAV_H, 5, colours[index]);
        tft.drawRoundRect(x, NAV_Y, NAV_BTN_W, NAV_H, 5, UI_PANEL_EDGE);

        tft.setTextColor(ILI9341_WHITE);
        int16_t textWidth = strlen(labels[index]) * 6;
        tft.setCursor(x + (NAV_BTN_W - textWidth) / 2, NAV_Y + 6);
        tft.print(labels[index]);
    }
}

// Bottom nav touch, shared by every screen
void handleNavTouch(int16_t x)
{
    if (x < navButtonX(1))
    {
        homeConnectionError = !checkNavidromeConnection();
        drawHome();
    }
    else if (x < navButtonX(2)) goBack();
    else if (x < navButtonX(3)) drawMixer();
    else if (x < navButtonX(4)) drawNowPlaying();
    else drawMic();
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

    // The shared nav bar carries HOME; no ad-hoc button here, so it does not
    // overlap the five equal cells.
    drawNavigationButtons();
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

    // Same as the placeholder: the shared bar is the navigation.
    drawNavigationButtons();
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

bool checkNavidromeConnection()
{
    String response;
    if (!navidromeRequest("ping", response)) return false;

    JsonDocument doc;
    DeserializationError error =
        deserializeJson(doc, response.c_str(), response.length());
    if (error)
    {
        Serial.printf("[NAVIDROME] ping JSON error: %s\n", error.c_str());
        return false;
    }

    String status = doc["subsonic-response"]["status"].as<String>();
    if (status != "ok")
    {
        const char* message = doc["subsonic-response"]["error"]["message"] | "";
        Serial.printf("[NAVIDROME] ping failed: %s %s\n",
                      status.c_str(), message);
        return false;
    }

    Serial.println("[NAVIDROME] ping OK");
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
        if (songCount >= sizeof(songs) / sizeof(songs[0])) break;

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

class PsramResponseStream : public Stream
{
public:
    bool begin(size_t capacity)
    {
        buffer = (uint8_t*)ps_malloc(capacity + 1);



























        
        if (!buffer) return false;
        bufferCapacity = capacity;
        bufferLength = 0;
        readPosition = 0;
        return true;
    }

    size_t write(uint8_t value) override
    {
        return write(&value, 1);
    }

    size_t write(const uint8_t* source, size_t count) override
    {
        size_t availableSpace = bufferCapacity - bufferLength;
        size_t bytesToWrite = min(count, availableSpace);
        if (bytesToWrite > 0)
        {
            memcpy(buffer + bufferLength, source, bytesToWrite);
            bufferLength += bytesToWrite;
        }
        return bytesToWrite;
    }

    int available() override { return bufferLength - readPosition; }

    int read() override
    {
        return available() > 0 ? buffer[readPosition++] : -1;
    }

    int peek() override
    {
        return available() > 0 ? buffer[readPosition] : -1;
    }

    void flush() override {}

    uint8_t* data() { return buffer; }
    size_t size() const { return bufferLength; }

    ~PsramResponseStream()
    {
        if (buffer) free(buffer);
    }

private:
    uint8_t* buffer = nullptr;
    size_t bufferCapacity = 0;
    size_t bufferLength = 0;
    size_t readPosition = 0;
};

bool loadPlaylistSongs(String playlistID)
{
    songCount = 0;
    songOffset = 0;

    String endpoint = "getPlaylist?id=";
    endpoint += playlistID;

    HTTPClient http;
    String url = makeApiURL(endpoint);
    http.begin(url);
    http.setConnectTimeout(5000);
    http.setTimeout(60000);

    int httpCode = http.GET();
    if (httpCode != HTTP_CODE_OK)
    {
        Serial.printf("[NAVIDROME] getPlaylist HTTP error: %d\n", httpCode);
        http.end();
        return false;
    }

    Serial.printf("[NAVIDROME] getPlaylist content length: %d bytes\n", http.getSize());
    PsramResponseStream response;
    const size_t maxResponseBytes = 2 * 1024 * 1024;
    if (!response.begin(maxResponseBytes))
    {
        Serial.println("[NAVIDROME] Could not allocate playlist response buffer");
        http.end();
        return false;
    }

    int bytesReceived = http.writeToStream(&response);
    http.end();
    if (bytesReceived < 0)
    {
        Serial.printf("[NAVIDROME] getPlaylist response read failed: %d\n", bytesReceived);
        return false;
    }

    size_t responseLength = response.size();
    uint8_t* responseData = response.data();
    while (responseLength > 0 && responseData[responseLength - 1] == '\0')
        responseLength--;
    responseData[responseLength] = '\0';

    Serial.printf("[NAVIDROME] getPlaylist received: %u bytes\n",
                  (unsigned)responseLength);

    JsonDocument filter;
    filter["subsonic-response"]["playlist"]["entry"][0]["id"] = true;
    filter["subsonic-response"]["playlist"]["entry"][0]["title"] = true;
    filter["subsonic-response"]["playlist"]["entry"][0]["artist"] = true;
    filter["subsonic-response"]["playlist"]["entry"][0]["album"] = true;
    filter["subsonic-response"]["playlist"]["entry"][0]["duration"] = true;

    JsonDocument doc;
    DeserializationError error =
        deserializeJson(doc, responseData, responseLength,
                        DeserializationOption::Filter(filter));

    if (error)
    {
        Serial.printf("[NAVIDROME] getPlaylist JSON error: %s\n", error.c_str());
        return false;
    }

    JsonArray entries = doc["subsonic-response"]["playlist"]["entry"];
    if (entries.isNull())
    {
        Serial.printf("[NAVIDROME] getPlaylist returned no entries for playlist %s\n",
                      playlistID.c_str());
        return false;
    }

    readSongArray(entries);
    if (songCount == 0)
        Serial.printf("[NAVIDROME] Playlist %s contains no songs\n", playlistID.c_str());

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
    radioMetadataDirty = true;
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
            // Bass page: CLEAN clears all effects, the other buttons toggle
            // their effect and bring its controls up on the left.
            if (x >= BASS_FX_BTN_X && x < BASS_FX_BTN_X + BASS_FX_BTN_W)
            {
                for (uint8_t slot = 0; slot < BASS_FX_COUNT; slot++)
                {
                    int16_t buttonY = bassEffectButtonY(slot);
                    if (y >= buttonY && y < buttonY + BASS_FX_BTN_H)
                    {
                        setBassEffect(slot);
                        drawBassEffectButtons();
                        drawBassLeftPanel();   // EQ <-> effect controls
                        return;
                    }
                }
            }

            // EQ on/off chip, on the EQ panel's header line.
            if (bassEqChipAtTouch(x, y))
            {
                toggleBassEq();
                drawBassEq();        // redraws the chip in its new state
                return;
            }

            // Preset chip in the header: cycle to this slot's next voicing.
            if (bassFxModelChipAtTouch(x, y))
            {
                nextBassFxModel(bassSelectedSlot);
                drawBassFxPanel();   // chip + sliders follow the preset
                return;
            }

            // Left half: EQ bands, or the selected effect's sliders.
            uint8_t effect = BASS_FX_CLEAN;
            int8_t param = bassFxParamAtTouch(x, y, effect);
            if (param >= 0)
            {
                setBassFxFromTouch(effect, (uint8_t)param, x);
                return;
            }

            if (bassSelectedSlot == BASS_FX_CLEAN)
            {
                int8_t band = bassEqBandAtX(x);
                if (band >= 0) setBassEqFromTouch((uint8_t)band, y);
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
            handleNavTouch(x);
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
    audio.setBufsize(16 * 1024, 1024 * 1024);
    bool audioPinsReady = audio.setPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);

    Serial.print("[AUDIO] I2S: ");
    Serial.println(audioPinsReady ? "OK" : "FAILED");

    audio.setVolume(21);

    // Bass input (PCM1808 ADC on I2S port 1) - processed independently of
    // the Navidrome stream. Capture runs on its own core-1 task, which needs
    // the effect delay lines in place before it starts.
    initBassEffectBuffers();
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
        Serial.println(" KB (recorder task starts on demand)");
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
    startOTA();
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
    handleOTA();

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
        millis() - lastStereoVuUpdate >= 250)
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

    // ---------------- TOUCH STATE ----------------
    static bool wasTouched = false;
    static int16_t touchStartX = 0, touchStartY = 0;
    static int16_t touchLastX = 0;
    static int16_t touchLastY = 0, touchMinY = 0, touchMaxY = 0;
    static bool touchActionSent = false;
    static bool draggingScrollbar = false;
    static int8_t draggingMixerFader = -1;
    static int8_t draggingBassEqBand = -1;
    static int8_t draggingBassFxParam = -1;
    static uint8_t draggingBassFxEffect = BASS_FX_CLEAN;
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
        draggingBassEqBand = -1;
        draggingBassFxParam = -1;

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
        else if (currentScreen == SCREEN_MIC)
        {
            uint8_t effect = BASS_FX_CLEAN;
            int8_t param = bassFxParamAtTouch(touchStartX, touchStartY, effect);

            if (param >= 0)
            {
                draggingBassFxEffect = effect;
                draggingBassFxParam = param;
                setBassFxFromTouch(effect, (uint8_t)param, touchStartX);
                touchActionSent = true;
            }
            else if (bassSelectedSlot == BASS_FX_CLEAN &&
                     touchStartX >= BASS_PANEL_LEFT_X &&
                     touchStartX < BASS_PANEL_LEFT_X + BASS_PANEL_LEFT_W &&
                     touchStartY >= BASS_EQ_TRACK_TOP - 8 &&
                     touchStartY <= BASS_EQ_TRACK_BOTTOM + 8)
            {
                draggingBassEqBand = bassEqBandAtX(touchStartX);
                if (draggingBassEqBand >= 0)
                {
                    setBassEqFromTouch((uint8_t)draggingBassEqBand, touchStartY);
                    touchActionSent = true;
                }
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

        if (draggingBassEqBand >= 0)
        {
            setBassEqFromTouch((uint8_t)draggingBassEqBand, touchLastY);
            touchActionSent = true;
        }
        else if (draggingBassFxParam >= 0)
        {
            setBassFxFromTouch(draggingBassFxEffect, (uint8_t)draggingBassFxParam,
                               touchLastX);
            touchActionSent = true;
        }
        else if (draggingMixerFader >= 0)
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

        if (draggingBassEqBand >= 0)
        {
            draggingBassEqBand = -1;
            wasTouched = false;
            return;
        }

        if (draggingBassFxParam >= 0)
        {
            draggingBassFxParam = -1;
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
