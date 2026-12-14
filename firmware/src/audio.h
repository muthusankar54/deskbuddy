#pragma once
#include <Arduino.h>

typedef void (*LevelFn)(float level);   // 0..1, for face animation
typedef bool (*HoldFn)();               // true while the talk button is held

namespace audio {
bool begin();

// Reads up to n (<= 512) mic samples as 16-bit PCM. Returns samples read; rms = 0..1.
size_t readMic(int16_t* out, size_t n, float& rms);
void flushMic();   // drop stale DMA audio before a fresh capture

// Button mode: records while hold() is true (max MAX_RECORD_SECONDS).
// Returns a complete WAV file in PSRAM; caller must free() it. nullptr on failure.
uint8_t* recordWav(HoldFn hold, LevelFn onLevel, size_t& outLen, uint32_t& outMs);

// Wake-word mode: starts with `preroll` samples, then records until you stop
// talking (VAD) or MAX_RECORD_SECONDS. heardSpeech=false if you said nothing.
uint8_t* recordCommand(const int16_t* preroll, size_t prerollLen, float noiseRms,
                       LevelFn onLevel, size_t& outLen, bool& heardSpeech);

// Plays a 16-bit PCM WAV (mono or stereo, any sample rate).
bool playWav(const uint8_t* wav, size_t len, LevelFn onLevel);

void chime();      // two-note "ding" for reminders
void blip();       // short "I'm listening" earcon after the wake word
void errorTone();  // low buzz
}
