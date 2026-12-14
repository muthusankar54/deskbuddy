#pragma once
#include <Arduino.h>

// What the OLED shows. Rendering runs in its own FreeRTOS task, so the
// face keeps animating while the main loop is blocked on HTTP or audio.
enum class Mood : uint8_t {
  Boot,       // logo + caption
  Idle,       // eyes that blink and look around + status bar
  Listening,  // 4 dots that stretch with your voice (ChatGPT voice style)
  Thinking,   // 4 dots bouncing in a wave
  Speaking,   // 4 dots driven by the speaker level + scrolling caption
  Happy,      // ^ ^ eyes
  Alert,      // reminder card
  Water,      // "Hey <name>! Time for water break" attention animation
  Error,      // x x eyes + caption
  Sleep       // closed eyes + z, dimmed (night)
};

namespace face {
void begin();
void setMood(Mood m);
Mood mood();
void setLevel(float level);              // 0..1 audio level for dots
void setCaption(const char* text);       // bottom line (boot / speaking / error)
void setAlert(const char* title, const char* body);
void setStatus(int batteryPct, float tempC, const char* weather, bool wifi, bool mqtt);
void setNight(bool night);
}
