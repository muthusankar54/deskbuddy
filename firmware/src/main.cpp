// DeskBuddy - ESP32-S3 voice desk assistant
//   "Hey Buddy" -> blip, dots listen until you stop talking
//              -> n8n: speech-to-text -> LLM -> text-to-speech -> plays reply
//   hold button -> push-to-talk fallback (works even if the wake service is down)
//   tap button  -> dismiss / acknowledge a reminder
// Hourly "Hey Alice - Time for water break" runs on the device itself,
// from WAKE_HOUR to SLEEP_HOUR. Other reminders come from n8n over MQTT.

#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <time.h>
#include "config.h"
#include "face.h"
#include "audio.h"
#include "net.h"

// ----------------------------------------------------------------- notices
struct Notice {
  char title[24];
  char body[240];     // the morning brief is the longest: up to 230 characters
  char spoken[240];   // what to say out loud (defaults to body)
  bool speak;
  bool water;
};
// Ring buffer for notices waiting their turn on the screen. It holds
// NOTICE_SLOTS - 1 of them: n8n sends every reminder due in the same minute at once.
#define NOTICE_SLOTS 9
static Notice queue[NOTICE_SLOTS];
static volatile uint8_t qHead = 0, qTail = 0;
static portMUX_TYPE qMux = portMUX_INITIALIZER_UNLOCKED;

static bool pushNotice(const Notice& n) {
  bool ok = false;
  portENTER_CRITICAL(&qMux);
  uint8_t next = (qTail + 1) % NOTICE_SLOTS;
  if (next != qHead) { queue[qTail] = n; qTail = next; ok = true; }
  portEXIT_CRITICAL(&qMux);
  if (!ok) Serial.println("[alert] queue full, notice dropped");
  return ok;
}
static bool popNotice(Notice& n) {
  bool ok = false;
  portENTER_CRITICAL(&qMux);
  if (qHead != qTail) { n = queue[qHead]; qHead = (qHead + 1) % NOTICE_SLOTS; ok = true; }
  portEXIT_CRITICAL(&qMux);
  return ok;
}

// MQTT payload: {"type":"reminder","title":"Reminder","text":"Stand-up call","speak":true}
static void onNotify(const char* json, size_t len) {
  JsonDocument doc;
  if (deserializeJson(doc, json, len)) return;
  Notice n = {};
  strlcpy(n.title, doc["title"] | "Reminder", sizeof(n.title));
  strlcpy(n.body, doc["text"] | "", sizeof(n.body));
  strlcpy(n.spoken, n.body, sizeof(n.spoken));
  n.speak = doc["speak"] | true;
  if (n.body[0]) pushNotice(n);
}

// ----------------------------------------------------------------- state
static bool alertActive = false;
static Notice currentAlert;
static uint32_t alertSince = 0;
static bool rechimed = false;
static time_t nextWaterAt = 0;        // wall-clock schedule (once NTP is synced)
static uint32_t nextWaterMs = 0;      // fallback when there is no clock
static uint32_t lastWeather = 0, lastStatus = 0, lastBattery = 0;
static float weatherTemp = NAN;
static int weatherCode = -1;
static int batteryPct = -1;
static bool lowBatteryWarned = false;

// wake-word stream state
static float noiseRms = 0.005f;                               // running room-noise estimate
static const size_t PREROLL = MIC_SAMPLE_RATE * PREROLL_MS / 1000;
static int16_t ring[PREROLL];                                 // last PREROLL_MS of idle audio
static size_t ringPos = 0;
static bool ringFull = false;
static bool streaming = false;

static bool buttonDown() { return digitalRead(PIN_BUTTON) == LOW; }

// ----------------------------------------------------------------- time helpers
static bool inSleepWindow(int hour) {
  return SLEEP_HOUR > WAKE_HOUR ? (hour >= SLEEP_HOUR || hour < WAKE_HOUR)
                                : (hour >= SLEEP_HOUR && hour < WAKE_HOUR);
}
static bool asleepNow() {
  struct tm tm;
  if (!net::timeOk() || !getLocalTime(&tm, 0)) return false;
  return inSleepWindow(tm.tm_hour);
}
// If t falls inside sleep hours, move it to the next WAKE_HOUR:00.
static time_t skipSleep(time_t t) {
  struct tm tm;
  localtime_r(&t, &tm);
  if (!inSleepWindow(tm.tm_hour)) return t;
  if (tm.tm_hour >= WAKE_HOUR) tm.tm_mday += 1;   // late evening -> tomorrow morning
  tm.tm_hour = WAKE_HOUR;
  tm.tm_min = 0;
  tm.tm_sec = 0;
  tm.tm_isdst = -1;
  return mktime(&tm);
}
// Next reminder one interval from now; if you are asleep now, the first one is WAKE_HOUR:00 sharp.
static void scheduleNextWater() {
  if (net::timeOk()) {
    time_t now = time(nullptr);
    nextWaterAt = asleepNow() ? skipSleep(now) : skipSleep(now + WATER_INTERVAL_MIN * 60);
  } else {
    nextWaterMs = millis() + WATER_INTERVAL_MIN * 60000UL;
  }
}

// ----------------------------------------------------------------- battery
static int readBatteryPct() {
#if PIN_BATTERY >= 0
  uint32_t mv = 0;
  for (int i = 0; i < 16; i++) mv += analogReadMilliVolts(PIN_BATTERY);
  float v = mv / 16.0f * BAT_DIVIDER / 1000.0f;
  if (v < 2.5f) return -1;  // nothing connected (running on USB only)
  const float vt[] = {3.30f, 3.60f, 3.70f, 3.80f, 3.90f, 4.00f, 4.15f};
  const int pt[] = {0, 10, 30, 50, 70, 85, 100};
  if (v <= vt[0]) return 0;
  for (int i = 1; i < 7; i++)
    if (v <= vt[i]) return pt[i - 1] + (int)((v - vt[i - 1]) / (vt[i] - vt[i - 1]) * (pt[i] - pt[i - 1]));
  return 100;
#else
  return -1;
#endif
}

// ----------------------------------------------------------------- voice
static void showError(const char* msg) {
  Serial.printf("[error] %s\n", msg);
  face::setCaption(msg);
  face::setMood(Mood::Error);
  audio::errorTone();
  delay(2500);
  face::setCaption("");
  face::setMood(Mood::Idle);
}

// Sends one recorded utterance to n8n and plays the answer. Frees wav.
static void handleUtterance(uint8_t* wav, size_t len) {
  if (!net::wifiOk()) { free(wav); showError("No Wi-Fi"); return; }
  face::setMood(Mood::Thinking);
  Serial.printf("[voice] sending %u bytes\n", (unsigned)len);
  net::Reply r = net::postVoice(wav, len);
  free(wav);

  if (r.status != 200 || (!r.wav && r.text.isEmpty())) {
    showError(r.error.length() ? r.error.c_str() : "No reply");
    return;
  }
  Serial.printf("[voice] reply: %s\n", r.text.c_str());
  face::setCaption(r.text.c_str());
  face::setMood(Mood::Speaking);
  if (r.wav) {
    audio::playWav(r.wav, r.wavLen, face::setLevel);
    free(r.wav);
  } else {
    delay(min<uint32_t>(6000, 1500 + r.text.length() * 60));  // text only: time to read it
  }
  if (r.emotion == "happy") { face::setMood(Mood::Happy); delay(1200); }
  face::setCaption("");
  face::setMood(Mood::Idle);
}

// Push-to-talk (button held)
static void talkButton() {
  face::setCaption("");
  face::setMood(Mood::Listening);
  size_t len = 0;
  uint32_t ms = 0;
  uint8_t* wav = audio::recordWav(buttonDown, face::setLevel, len, ms);
  if (!wav) { showError("Mic error"); return; }
  if (ms < MIN_RECORD_MS) { free(wav); face::setMood(Mood::Idle); return; }   // just a tap
  handleUtterance(wav, len);
}

// "Hey Buddy" heard
static void talkWake() {
  streaming = false;
  face::setCaption("");
  face::setMood(Mood::Listening);
  audio::blip();

  // unroll the pre-roll ring buffer (oldest sample first)
  static int16_t pre[PREROLL];
  size_t preLen = ringFull ? PREROLL : ringPos;
  if (ringFull) {
    memcpy(pre, ring + ringPos, (PREROLL - ringPos) * 2);
    memcpy(pre + (PREROLL - ringPos), ring, ringPos * 2);
  } else {
    memcpy(pre, ring, ringPos * 2);
  }
  ringPos = 0;
  ringFull = false;

  size_t len = 0;
  bool heard = false;
  uint8_t* wav = audio::recordCommand(pre, preLen, noiseRms, face::setLevel, len, heard);
  if (!wav) { showError("Mic error"); return; }
  if (!heard) { free(wav); face::setMood(Mood::Idle); return; }   // said nothing after the wake word
  handleUtterance(wav, len);
}

// Idle: stream mic audio to the wake service, keep a pre-roll + noise estimate.
static void wakeListen() {
#if WAKE_WORD_ENABLED
  bool want = net::wifiOk() && !alertActive && face::mood() == Mood::Idle && (WAKE_AT_NIGHT || !asleepNow());
  if (!want) { streaming = false; return; }
  if (!streaming) { audio::flushMic(); net::clearWake(); streaming = true; }

  static int16_t frame[512];
  float rms;
  size_t k = audio::readMic(frame, 512, rms);   // ~32 ms; paces the main loop
  if (!k) return;
  net::streamAudio(frame, k);

  // noise floor follows quiet frames quickly and loud frames very slowly
  noiseRms += (rms - noiseRms) * (rms < noiseRms * 2 ? 0.05f : 0.002f);

  for (size_t i = 0; i < k; i++) {
    ring[ringPos++] = frame[i];
    if (ringPos == PREROLL) { ringPos = 0; ringFull = true; }
  }
#endif
}

// ----------------------------------------------------------------- alerts
static void sayIt(const char* text) {
  if (!net::wifiOk()) return;
  net::Reply r = net::say(text);
  if (r.wav) { audio::playWav(r.wav, r.wavLen, nullptr); free(r.wav); }
}

static void startAlert(const Notice& n) {
  streaming = false;
  currentAlert = n;
  alertActive = true;
  alertSince = millis();
  rechimed = false;
  Serial.printf("[alert] %s: %s\n", n.title, n.body);
  face::setAlert(n.title, n.body);
  face::setMood(n.water ? Mood::Water : Mood::Alert);
  audio::chime();
  if (n.speak) sayIt(n.spoken[0] ? n.spoken : n.body);
}

static void endAlert(bool acknowledged) {
  if (acknowledged) {
    JsonDocument doc;
    doc["type"] = currentAlert.water ? "water_ack" : "reminder_ack";
    if (!currentAlert.water) doc["text"] = currentAlert.body;
    char buf[256];
    serializeJson(doc, buf, sizeof(buf));
    net::publish(TOPIC_EVENT, buf);
  }
  alertActive = false;
  face::setMood(Mood::Idle);
}

static void checkAlertTimers() {
  if (!alertActive) return;
  uint32_t age = millis() - alertSince;
  if (currentAlert.water) {
    if (!rechimed && age > WATER_RECHIME_MIN * 60000UL) { rechimed = true; audio::chime(); }
    if (age > WATER_ALERT_MAX_MIN * 60000UL) endAlert(false);
  } else if (age > ALERT_TIMEOUT_S * 1000UL) {
    endAlert(false);
  }
}

static void checkWater() {
  if (alertActive) return;
  if (net::timeOk()) {
    if (!nextWaterAt) { scheduleNextWater(); return; }   // first sync after boot
    if (time(nullptr) < nextWaterAt) return;
    if (asleepNow()) { nextWaterAt = skipSleep(time(nullptr)); return; }
  } else {
    if (millis() < nextWaterMs) return;
  }
  scheduleNextWater();   // every hour from this one, acknowledged or not

  Notice n = {};
  strlcpy(n.title, "Hey " USER_NAME, sizeof(n.title));
  strlcpy(n.body, "Time for water break", sizeof(n.body));
  strlcpy(n.spoken, "Hey " USER_NAME ", time for a water break.", sizeof(n.spoken));
  n.speak = true;
  n.water = true;
  startAlert(n);
}

// ----------------------------------------------------------------- periodic
static void periodic() {
  uint32_t now = millis();

  if (now - lastBattery > 30000 || !lastBattery) {
    lastBattery = now;
    batteryPct = readBatteryPct();
    if (batteryPct >= 0 && batteryPct < 10 && !lowBatteryWarned) {
      lowBatteryWarned = true;
      Notice n = {};
      strlcpy(n.title, "Battery", sizeof(n.title));
      strlcpy(n.body, "Battery low - please plug me in.", sizeof(n.body));
      pushNotice(n);
    }
    if (batteryPct > 30) lowBatteryWarned = false;
  }

  if (net::wifiOk() && (now - lastWeather > WEATHER_REFRESH_MIN * 60000UL || !lastWeather)) {
    lastWeather = now;
    if (!net::fetchWeather(weatherTemp, weatherCode)) lastWeather = now - (WEATHER_REFRESH_MIN - 2) * 60000UL;
  }

  if (now - lastStatus > STATUS_PUBLISH_S * 1000UL && net::mqttOk()) {
    lastStatus = now;
    char buf[200];
    snprintf(buf, sizeof(buf),
             "{\"online\":true,\"battery\":%d,\"rssi\":%d,\"uptime_s\":%lu,\"heap\":%u,\"listening\":%s,\"next_water\":%ld}",
             batteryPct, (int)WiFi.RSSI(), (unsigned long)(now / 1000), (unsigned)ESP.getFreeHeap(),
             streaming ? "true" : "false", (long)nextWaterAt);
    net::publish(TOPIC_STATUS, buf, true);
  }

  face::setNight(asleepNow());
  face::setStatus(batteryPct, weatherTemp, net::weatherLabel(weatherCode), net::wifiOk(), net::mqttOk());
}

// ----------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
#if PIN_BATTERY >= 0
  analogSetPinAttenuation(PIN_BATTERY, ADC_11db);
#endif
  face::begin();
  face::setCaption("starting...");
  if (!psramFound()) Serial.println("[warn] PSRAM not found - check board_build.arduino.memory_type");
  if (!audio::begin()) face::setCaption("audio init failed");

  face::setCaption("connecting Wi-Fi");
  net::begin(onNotify);
  face::setCaption(net::wifiOk() ? "say \"Hey Buddy\"" : "offline mode");
  audio::chime();
  delay(1500);
  face::setCaption("");
  face::setMood(Mood::Idle);

  nextWaterMs = millis() + WATER_INTERVAL_MIN * 60000UL;   // used only until the clock syncs
}

void loop() {
  net::loop();
  periodic();

  // button: debounce, then push-to-talk (idle) or acknowledge (alert)
  static uint32_t downSince = 0;
  if (buttonDown()) {
    if (!downSince) downSince = millis();
    if (millis() - downSince > 30) {
      downSince = 0;
      streaming = false;
      if (alertActive) {
        endAlert(true);
        while (buttonDown()) delay(10);
      } else {
        talkButton();
      }
      net::clearWake();
    }
  } else {
    downSince = 0;
  }

  checkAlertTimers();

  if (!alertActive) {
    Notice n;
    if (popNotice(n)) startAlert(n);
    else checkWater();
  }

  if (net::takeWake() && !alertActive && face::mood() == Mood::Idle) {
    talkWake();
    net::clearWake();   // ignore anything that arrived while we were busy
  }

  wakeListen();
  if (!streaming) delay(10);   // when streaming, the mic read already paces the loop
}
