#pragma once
#ifdef DESKBUDDY_SIM
#include "sim_secrets.h"   // desktop simulator (firmware/sim): test values, no real credentials
#else
#include "secrets.h"
#endif

// =============================================================
//  Pin map - ESP32-S3 DevKitC-1 (N16R8)
//  Avoid: GPIO 0/3/45/46 (strapping), 19/20 (USB),
//         26-32 (flash), 33-37 (octal PSRAM on R8 modules)
// =============================================================
#define PIN_OLED_SDA   8     // SSD1306 / SH1106 I2C
#define PIN_OLED_SCL   9

#define PIN_MIC_SCK    4     // INMP441: SCK
#define PIN_MIC_WS     5     // INMP441: WS
#define PIN_MIC_SD     6     // INMP441: SD   (L/R pin -> GND)

#define PIN_AMP_BCLK   15    // MAX98357A: BCLK
#define PIN_AMP_LRC    16    // MAX98357A: LRC
#define PIN_AMP_DIN    7     // MAX98357A: DIN
#define PIN_AMP_SD     17    // MAX98357A: SD (mute between replies). -1 if SD is tied to VIN

#define PIN_BUTTON     2     // tactile button to GND. Set 0 to test with the BOOT button
#define PIN_BATTERY    1     // battery+ -> 100k -> GPIO1 -> 100k -> GND.  -1 to disable
#define BAT_DIVIDER    2.0f  // (R1+R2)/R2

// 0 = 0.96" SSD1306 128x64, 1 = 1.3" SH1106 128x64
#define OLED_SH1106    0

// =============================================================
//  Audio
// =============================================================
#define MIC_SAMPLE_RATE     16000
#define MIC_SHIFT           14      // 32-bit -> 16-bit. Lower = louder (12..16)
#define MIC_USE_RIGHT       0       // set 1 if recordings are silent (L/R pin tied high)
#define MAX_RECORD_SECONDS  8
#define MIN_RECORD_MS       400     // shorter button press = tap, not speech
#define SPEAKER_VOLUME      0.6f    // 0.0 .. 1.0

// =============================================================
//  You + your day
// =============================================================
#define USER_NAME            "Alice"
#define TZ_INFO              "IST-5:30"   // POSIX TZ string (India)
#define SLEEP_HOUR           23           // 11 PM: water reminders stop, screen dims
#define WAKE_HOUR            7            //  7 AM: first water reminder of the day

// =============================================================
//  Wake word ("Hey Buddy")
//  While idle the mic audio streams to the wake-word service on your
//  server (LAN only). Nothing goes to speech-to-text / the LLM until
//  the wake phrase is detected.
// =============================================================
#define WAKE_WORD_ENABLED    1
#define WAKE_PORT            7777         // udp port of the wakeword container
#define WAKE_AT_NIGHT        0            // 0 = stop listening between SLEEP_HOUR and WAKE_HOUR
#define PREROLL_MS           400          // audio kept from just before the wake word fires
#define VAD_SILENCE_MS       900          // stop recording after this much silence
#define VAD_NO_SPEECH_MS     4000         // give up if you say nothing after "Hey Buddy"
#define VAD_BLIP_GUARD_MS    300          // the mic hears the "listening" blip: ignore that much when judging speech
#define VAD_MIN_RMS          0.010f       // speech threshold floor (0..1)
#define VAD_NOISE_FACTOR     3.0f         // speech = louder than 3x the room noise

// =============================================================
//  Reminders
// =============================================================
#define WATER_INTERVAL_MIN   60           // every hour while you are awake
#define WATER_ALERT_MAX_MIN  10           // water animation stays up to 10 min (tap = done)
#define WATER_RECHIME_MIN    5            // chime again if not acknowledged
#define ALERT_TIMEOUT_S      120          // auto-dismiss other reminders
#define WEATHER_REFRESH_MIN  30
#define STATUS_PUBLISH_S     60

// HTTP timeout for the voice round trip (STT + LLM + TTS on a CPU can be slow)
#define VOICE_TIMEOUT_MS     60000

// MQTT topics
#define MQTT_CLIENT_ID       "deskbuddy-01"
#define TOPIC_NOTIFY         "deskbuddy/notify"   // n8n -> device
#define TOPIC_EVENT          "deskbuddy/event"    // device -> n8n (acks)
#define TOPIC_STATUS         "deskbuddy/status"   // device -> broker (retained)
#define TOPIC_WAKE           "deskbuddy/wake"     // wakeword service -> device

// n8n webhook endpoints (paths must match the Webhook nodes)
#define URL_VOICE  N8N_BASE "/webhook/deskbuddy/voice"
#define URL_SAY    N8N_BASE "/webhook/deskbuddy/say"

#ifndef WAKE_HOST
#define WAKE_HOST  MQTT_HOST   // wakeword container runs on the same machine
#endif
