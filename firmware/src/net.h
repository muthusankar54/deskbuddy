#pragma once
#include <Arduino.h>

typedef void (*NotifyFn)(const char* json, size_t len);

namespace net {
struct Reply {
  int status = 0;          // HTTP status, or negative HTTPClient error
  String text;             // assistant reply (from X-Reply-Text header)
  String emotion;          // "happy" | "neutral" ... (X-Emotion header)
  uint8_t* wav = nullptr;  // WAV bytes in PSRAM (caller frees with free())
  size_t wavLen = 0;
  String error;
};

void begin(NotifyFn onNotify);
void loop();                       // keeps Wi-Fi + MQTT alive, call often
bool wifiOk();
bool mqttOk();
bool timeOk();

Reply postVoice(const uint8_t* wav, size_t len);  // push-to-talk round trip
Reply say(const char* text);                      // TTS only (spoken reminders)
bool fetchWeather(float& tempC, int& code);       // Open-Meteo, no API key
const char* weatherLabel(int code);
void publish(const char* topic, const char* payload, bool retain = false);

// Wake word: stream idle mic audio to the wakeword service (UDP, LAN only)
void streamAudio(const int16_t* pcm, size_t samples);
bool takeWake();   // true once after the service heard "Hey Buddy"
void clearWake();
}
