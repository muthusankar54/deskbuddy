// DeskBuddy offline tests.
// The real firmware (../src) runs on the simulated board with a virtual clock,
// a fake MQTT broker and a fake n8n server. Each scenario runs in its own
// process:   build/test_offline <scenario>      (no argument lists them)
#include <Arduino.h>
#include "config.h"
#include "face.h"
#include "sim.h"

#include <unistd.h>
#include <functional>
#include <map>
#include <string>
#include <vector>

void setup();
void loop();

// ------------------------------------------------------------------ checks
static int checks = 0, failures = 0;
#define CHECK(cond, fmt, ...)                                                      \
  do {                                                                             \
    checks++;                                                                      \
    if (!(cond)) {                                                                 \
      failures++;                                                                  \
      printf("  FAIL line %d: %s   [" fmt "]\n", __LINE__, #cond, ##__VA_ARGS__);  \
    }                                                                              \
  } while (0)
#define NEAR(a, b, tol) (fabs((double)(a) - (double)(b)) <= (double)(tol))

// ------------------------------------------------------------------ mood trace + planned screenshots
struct Seen { uint64_t t; Mood m; time_t wall; };
static std::vector<Seen> trace;
struct Shot { Mood m; uint32_t afterMs; std::string name; bool done; };
static std::vector<Shot> shots;

static void probe() {
  Mood m = face::mood();
  uint64_t now = sim::nowMs();
  if (trace.empty() || trace.back().m != m) trace.push_back({now, m, time(nullptr)});
  for (auto& s : shots)
    if (!s.done && s.m == m && now - trace.back().t >= s.afterMs) { sim::screenshot(s.name); s.done = true; }
  sim::after(10, probe);
}
static void shotWhen(Mood m, uint32_t afterMs, const char* name) { shots.push_back({m, afterMs, name, false}); }
// first time the mood was entered at or after `from`, or 0
static uint64_t whenMood(Mood m, uint64_t from) {
  for (auto& s : trace)
    if (s.m == m && s.t >= from) return s.t;
  return 0;
}
static int countMood(Mood m, uint64_t from = 0) {
  int n = 0;
  for (auto& s : trace) n += (s.m == m && s.t >= from);
  return n;
}
static bool moodIs(Mood m) { return face::mood() == m; }

static void runFor(uint32_t ms) {
  uint64_t end = sim::nowMs() + ms;
  while (sim::nowMs() < end) loop();
}
static bool runUntil(const std::function<bool()>& cond, uint32_t maxMs) {
  uint64_t end = sim::nowMs() + maxMs;
  while (sim::nowMs() < end) {
    if (cond()) return true;
    loop();
  }
  return cond();
}
static void press(uint32_t ms) {
  sim::setButton(true);
  sim::after(ms, [] { sim::setButton(false); });
}
static std::string clockNow() {
  time_t t = time(nullptr);
  struct tm tm;
  localtime_r(&t, &tm);
  char b[16];
  strftime(b, sizeof(b), "%H:%M:%S", &tm);
  return b;
}
static std::string clockOf(time_t t) {
  struct tm tm;
  localtime_r(&t, &tm);
  char b[16];
  strftime(b, sizeof(b), "%H:%M:%S", &tm);
  return b;
}

// ------------------------------------------------------------------ WAV helpers
static void put32(std::string& s, uint32_t v) { s.append((const char*)&v, 4); }
static void put16(std::string& s, uint16_t v) { s.append((const char*)&v, 2); }

// A tone as a WAV file. streamed = data size 0xFFFFFFFF (as streaming TTS servers send),
// extraChunk = a LIST chunk before the data.
static std::string toneWav(double secs, uint32_t rate, int ch, double hz, double amp, bool streamed = false,
                           bool extraChunk = false) {
  size_t frames = (size_t)(secs * rate);
  std::string pcm;
  for (size_t i = 0; i < frames; i++) {
    int16_t v = (int16_t)(sin(2 * M_PI * hz * i / rate) * amp * 32767);
    for (int c = 0; c < ch; c++) put16(pcm, (uint16_t)v);
  }
  std::string list;
  if (extraChunk) { list = "LIST"; put32(list, 10); list += "INFOISFTxx"; }
  std::string w = "RIFF";
  put32(w, streamed ? 0xFFFFFFFFu : (uint32_t)(36 + list.size() + pcm.size()));
  w += "WAVEfmt ";
  put32(w, 16); put16(w, 1); put16(w, ch); put32(w, rate); put32(w, rate * ch * 2); put16(w, ch * 2); put16(w, 16);
  w += list;
  w += "data";
  put32(w, streamed ? 0xFFFFFFFFu : (uint32_t)pcm.size());
  return w + pcm;
}

struct WavInfo {
  bool ok = false;
  int fmt = 0, ch = 0, bits = 0;
  uint32_t rate = 0, riffSize = 0, dataSize = 0;
  std::vector<int16_t> pcm;
  double seconds() const { return rate ? (double)pcm.size() / rate : 0; }
  double rms(double fromS, double toS) const {
    size_t a = std::min(pcm.size(), (size_t)(fromS * rate)), b = std::min(pcm.size(), (size_t)(toS * rate));
    if (b <= a) return 0;
    double sum = 0;
    for (size_t i = a; i < b; i++) sum += (double)pcm[i] * pcm[i];
    return sqrt(sum / (b - a)) / 32768.0;
  }
};
// The device always writes the plain 44-byte header, so parse exactly that.
static WavInfo parseWav(const std::string& d) {
  WavInfo w;
  if (d.size() < 44 || d.compare(0, 4, "RIFF") || d.compare(8, 8, "WAVEfmt ") || d.compare(36, 4, "data")) return w;
  auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, d.data() + o, 4); return v; };
  auto u16 = [&](size_t o) { uint16_t v; memcpy(&v, d.data() + o, 2); return v; };
  w.riffSize = u32(4); w.fmt = u16(20); w.ch = u16(22); w.rate = u32(24); w.bits = u16(34); w.dataSize = u32(40);
  w.pcm.resize((d.size() - 44) / 2);
  memcpy(w.pcm.data(), d.data() + 44, w.pcm.size() * 2);
  w.ok = true;
  return w;
}

// ------------------------------------------------------------------ fake n8n + weather server
static std::string encodeURIComponent(const std::string& s) {
  std::string out;
  char b[4];
  for (unsigned char c : s) {
    if (isalnum(c) || strchr("-_.!~*'()", c)) out += (char)c;
    else { snprintf(b, sizeof(b), "%%%02X", c); out += b; }
  }
  return out;
}
static std::string decodeQuery(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size()) { out += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
    else if (s[i] == '+') out += ' ';
    else out += s[i];
  }
  return out;
}

static struct Server {
  int voiceCalls = 0, sayCalls = 0, weatherCalls = 0;
  std::vector<std::string> said;
  sim::HttpReq lastVoice;
  int voiceStatus = 200, sayStatus = 200, weatherStatus = 200;
  uint32_t voiceDelayMs = 2500;
  std::string replyText = "Okay, I will remind you at five.";
  std::string emotion = "neutral";
  std::string replyWav;      // empty = 1.2 s of 440 Hz at 24 kHz mono
  std::string replyType = "audio/wav";
  bool textOnly = false;     // n8n's fallback when text-to-speech failed
} srv;

static sim::HttpResp handle(const sim::HttpReq& q) {
  sim::HttpResp r;
  if (q.url.find("open-meteo.com") != std::string::npos) {
    srv.weatherCalls++;
    r.status = srv.weatherStatus;
    r.delayMs = 300;
    r.headers["Content-Type"] = "application/json; charset=utf-8";
    r.body = "{\"latitude\":19.08,\"current\":{\"time\":\"2026-12-14T09:15\",\"temperature_2m\":27.4,\"weather_code\":2}}";
    return r;
  }
  auto key = q.headers.find("X-DeskBuddy-Key");
  if (key == q.headers.end() || key->second != DESKBUDDY_KEY) { r.status = 403; return r; }   // n8n header auth

  if (q.url.find("/webhook/deskbuddy/voice") != std::string::npos) {
    srv.voiceCalls++;
    srv.lastVoice = q;
    r.delayMs = srv.voiceDelayMs;
    r.status = srv.voiceStatus;
    if (r.status != 200) { r.headers["Content-Type"] = "application/json"; r.body = "{\"message\":\"Error in workflow\"}"; return r; }
    r.headers["X-Reply-Text"] = encodeURIComponent(srv.replyText);
    if (srv.textOnly) {
      r.headers["Content-Type"] = "application/json; charset=utf-8";
      r.body = "{\"reply\":\"" + srv.replyText + "\"}";
      return r;
    }
    r.headers["Content-Type"] = srv.replyType;
    r.headers["X-Emotion"] = srv.emotion;
    r.body = srv.replyWav.empty() ? toneWav(1.2, 24000, 1, 440, 0.5) : srv.replyWav;
    r.chunked = true;
    return r;
  }
  if (q.url.find("/webhook/deskbuddy/say") != std::string::npos) {
    srv.sayCalls++;
    size_t p = q.url.find("?text=");
    srv.said.push_back(p == std::string::npos ? "" : decodeQuery(q.url.substr(p + 6)));
    r.status = srv.sayStatus;
    r.delayMs = 700;
    if (r.status != 200) return r;
    r.headers["Content-Type"] = "audio/wav";
    r.headers["X-Reply-Text"] = encodeURIComponent(srv.said.back());
    r.body = toneWav(1.0, 24000, 1, 330, 0.5);
    r.chunked = true;
    return r;
  }
  r.status = 404;
  return r;
}

static void boot(int h = 9, int mi = 17, int s = 0, float battery = 3.95f) {
  sim::httpHandler = handle;
  sim::setWallClock(2026, 12, 14, h, mi, s);
  sim::setBatteryVolts(battery);
  probe();
  setup();
}

static const sim::MqttMsg* lastOut(const char* topic) {
  for (size_t i = sim::mqttOut.size(); i-- > 0;)
    if (sim::mqttOut[i].topic == topic) return &sim::mqttOut[i];
  return nullptr;
}
static int countOut(const char* topic, const char* contains = "") {
  int n = 0;
  for (auto& m : sim::mqttOut) n += (m.topic == topic && m.payload.find(contains) != std::string::npos);
  return n;
}
static std::string notice(const std::string& text, bool speak = true, const char* title = "Reminder") {
  return std::string("{\"type\":\"reminder\",\"title\":\"") + title + "\",\"text\":\"" + text + "\",\"speak\":" +
         (speak ? "true" : "false") + "}";
}
// Pitch of the audible part of a burst (ignores the silent tail).
static float pitch(const sim::Play& p, double fromS = 0, double toS = 1e9) {
  size_t a = std::min(p.pcm.size(), (size_t)(fromS * p.rate)), b = std::min(p.pcm.size(), (size_t)(toS * p.rate));
  int thr = (int)(p.peak() * 32768 * 0.05f);
  while (a < b && abs(p.pcm[a]) <= thr) a++;
  while (b > a && abs(p.pcm[b - 1]) <= thr) b--;
  if (b - a < 16) return 0;
  size_t cross = 0;
  for (size_t i = a + 1; i < b; i++) cross += ((p.pcm[i - 1] < 0) != (p.pcm[i] < 0));
  return cross / 2.0f / ((float)(b - a) / p.rate);
}

// =================================================================== scenarios
// Power-on, the idle face, the wake-word audio stream and the status message.
static void t_boot_idle() {
  sim::at(900, [] { sim::screenshot("01-boot"); });
  boot();
  CHECK(moodIs(Mood::Idle), "mood after setup");
  CHECK(sim::plays.size() == 1, "boot chime, got %zu bursts", sim::plays.size());
  if (!sim::plays.empty()) {
    auto& c = sim::plays[0];
    CHECK(c.rate == 24000, "%u", c.rate);
    CHECK(NEAR(c.seconds(), 0.35, 0.06), "chime %.3f s", c.seconds());
    CHECK(NEAR(c.peak(), 0.5 * SPEAKER_VOLUME, 0.03), "peak %.2f", c.peak());
    CHECK(NEAR(pitch(c, 0, 0.14), 880, 30) && NEAR(pitch(c, 0.15, 0.29), 1318, 40), "notes %.0f / %.0f Hz",
          pitch(c, 0, 0.14), pitch(c, 0.15, 0.29));
  }
  runFor(3000);
  sim::screenshot("02-idle");
  CHECK(srv.weatherCalls == 1, "weather fetched %d times", srv.weatherCalls);
  CHECK(!sim::wifiSleep, "Wi-Fi modem sleep must be off while streaming audio");
  CHECK(sim::pixelsOn(0, 56, 30, 63) > 10, "clock missing");
  CHECK(sim::pixelsOn(32, 56, 95, 63) > 20, "weather text missing");
  CHECK(sim::pixel(100, 59), "connectivity dot should be filled (Wi-Fi + MQTT)");
  CHECK(sim::pixelsOn(107, 56, 127, 63) > 20, "battery icon missing");
  CHECK(sim::pixelsOn(20, 6, 108, 42) > 300, "eyes missing");

  uint64_t b0 = sim::udpBytes, p0 = sim::udpPackets;
  uint32_t f0 = sim::frames;
  runFor(5000);
  double rate = (sim::udpBytes - b0) / 5.0;
  CHECK(NEAR(rate, 32000, 1600), "wake stream %.0f bytes/s", rate);
  CHECK((sim::udpBytes - b0) / (sim::udpPackets - p0) == 1024, "packet size");
  CHECK(NEAR(sim::frames - f0, 150, 12), "%u frames in 5 s", sim::frames - f0);
  runFor(4000);
  sim::screenshot("03-idle-later");

  runFor(60000);
  const sim::MqttMsg* st = lastOut(TOPIC_STATUS);
  CHECK(st != nullptr, "no status message");
  if (st) {
    CHECK(st->retain, "status must be retained");
    CHECK(st->payload.find("\"online\":true") != std::string::npos, "%s", st->payload.c_str());
    CHECK(st->payload.find("\"battery\":77") != std::string::npos || st->payload.find("\"battery\":78") != std::string::npos,
          "%s", st->payload.c_str());
    CHECK(st->payload.find("\"listening\":true") != std::string::npos, "%s", st->payload.c_str());
  }
  CHECK(sim::mqttSubs.count(TOPIC_NOTIFY) && sim::mqttSubs.count(TOPIC_WAKE), "subscriptions");
  runFor(30 * 60 * 1000);
  CHECK(srv.weatherCalls == 2, "weather refreshed after 30 min: %d", srv.weatherCalls);
  CHECK(countMood(Mood::Water) == 0, "no water reminder in the first 31 minutes");
}

// "Hey Buddy" -> blip -> listen until you stop -> thinking -> spoken reply -> happy -> idle.
static void t_wake_voice() {
  boot();
  runFor(3000);
  srv.replyText = "It's 27 degrees and partly cloudy. No rain today!";
  srv.emotion = "happy";
  shotWhen(Mood::Listening, 1100, "04-listening");
  shotWhen(Mood::Thinking, 1000, "05-thinking");
  shotWhen(Mood::Speaking, 600, "06-speaking");
  shotWhen(Mood::Happy, 300, "07-happy");
  size_t p0 = sim::plays.size();
  uint64_t t0 = sim::nowMs(), pk0 = sim::udpPackets;
  CHECK(sim::mqttInject(TOPIC_WAKE, "{\"score\":0.91}"), "wake message not deliverable");
  sim::micSpeech(2000, 0.08f, 500);
  uint64_t speechEnd = t0 + 2500;
  CHECK(runUntil([] { return srv.voiceCalls == 1 && moodIs(Mood::Idle); }, 20000), "voice round trip did not finish");
  uint64_t pkBusy = sim::udpPackets;

  uint64_t tListen = whenMood(Mood::Listening, t0), tThink = whenMood(Mood::Thinking, t0),
           tSpeak = whenMood(Mood::Speaking, t0), tHappy = whenMood(Mood::Happy, t0);
  CHECK(tListen && tListen - t0 <= 80, "listening after %llu ms", tListen - t0);
  CHECK(tThink && NEAR(tThink, speechEnd + VAD_SILENCE_MS, 150), "stopped listening %lld ms after speech ended (want %d)",
        (long long)tThink - (long long)speechEnd, VAD_SILENCE_MS);
  CHECK(tSpeak && NEAR(tSpeak - tThink, srv.voiceDelayMs, 150), "thinking lasted %llu ms", tSpeak - tThink);
  CHECK(tHappy != 0, "happy face missing");
  CHECK(pkBusy - pk0 <= 2, "audio must not stream while busy (%llu packets)", pkBusy - pk0);

  CHECK(sim::plays.size() == p0 + 2, "blip + reply expected, got %zu bursts", sim::plays.size() - p0);
  if (sim::plays.size() >= p0 + 2) {
    auto& blip = sim::plays[p0];
    auto& reply = sim::plays[p0 + 1];
    CHECK(NEAR(pitch(blip), 1568, 50), "blip %.0f Hz", pitch(blip));
    CHECK(NEAR(reply.seconds(), 1.2 + 0.064, 0.03), "reply %.3f s", reply.seconds());
    CHECK(NEAR(pitch(reply), 440, 10) && reply.rate == 24000, "reply %.0f Hz at %u", pitch(reply), reply.rate);
    CHECK(NEAR(reply.peak(), 0.5 * SPEAKER_VOLUME, 0.02), "reply peak %.2f", reply.peak());
  }
  auto& q = srv.lastVoice;
  CHECK(q.method == "POST" && q.headers["Content-Type"] == "audio/wav", "%s %s", q.method.c_str(),
        q.headers["Content-Type"].c_str());
  WavInfo w = parseWav(q.body);
  CHECK(w.ok && w.fmt == 1 && w.ch == 1 && w.bits == 16 && w.rate == 16000, "recording format");
  CHECK(w.riffSize == q.body.size() - 8 && w.dataSize == q.body.size() - 44, "WAV header sizes");
  double want = (tThink - t0) / 1000.0 + PREROLL_MS / 1000.0;
  CHECK(NEAR(w.seconds(), want, 0.25), "recording %.2f s, want about %.2f", w.seconds(), want);
  CHECK(w.rms(1.2, 2.6) > 0.04, "speech missing from the recording (rms %.3f)", w.rms(1.2, 2.6));
  runFor(2000);
  CHECK(sim::udpPackets - pkBusy >= 50, "wake stream did not resume");
  CHECK(srv.voiceCalls == 1, "%d calls", srv.voiceCalls);
}

// Wake word, then nothing: must give up quietly. The mic hears the blip, which must not count as speech.
static void t_wake_silence() {
  boot();
  runFor(3000);
  uint64_t t0 = sim::nowMs();
  sim::mqttInject(TOPIC_WAKE, "{}");
  runUntil([t0] { return whenMood(Mood::Listening, t0) && moodIs(Mood::Idle); }, 12000);
  uint64_t took = sim::nowMs() - t0;
  CHECK(srv.voiceCalls == 0, "sent a recording with no speech in it");
  CHECK(NEAR(took, VAD_NO_SPEECH_MS + 150, 300), "gave up after %llu ms (want about %d)", took, VAD_NO_SPEECH_MS);
  CHECK(countMood(Mood::Error, t0) == 0, "silence is not an error");
}

// Wake word, a pause to think, then the request: the pause must not end the recording.
static void t_wake_late_speech() {
  boot();
  runFor(3000);
  uint64_t t0 = sim::nowMs();
  sim::mqttInject(TOPIC_WAKE, "{}");
  sim::micSpeech(1500, 0.08f, 1800);
  runUntil([] { return srv.voiceCalls >= 1 && moodIs(Mood::Idle); }, 20000);
  CHECK(srv.voiceCalls == 1, "%d voice requests", srv.voiceCalls);
  WavInfo w = parseWav(srv.lastVoice.body);
  CHECK(w.seconds() > 4.3 && w.seconds() < 5.1, "recording %.2f s", w.seconds());
  CHECK(w.rms(2.4, 3.5) > 0.04, "the request is not in the recording (rms %.3f)", w.rms(2.4, 3.5));
  (void)t0;
}

// Talking for longer than the limit: cut at MAX_RECORD_SECONDS and still answered.
static void t_wake_long() {
  boot();
  runFor(3000);
  sim::mqttInject(TOPIC_WAKE, "{}");
  sim::micSpeech(12000, 0.08f, 300);
  runUntil([] { return srv.voiceCalls >= 1 && moodIs(Mood::Idle); }, 30000);
  CHECK(srv.voiceCalls == 1, "%d", srv.voiceCalls);
  CHECK(srv.lastVoice.body.size() == 44 + (size_t)MAX_RECORD_SECONDS * MIC_SAMPLE_RATE * 2, "%zu bytes",
        srv.lastVoice.body.size());
}

// A loud room (fan): the speech threshold follows the noise.
static void t_noisy_room() {
  sim::micNoise(0.02f);
  boot();
  runFor(20000);
  uint64_t t0 = sim::nowMs();
  sim::mqttInject(TOPIC_WAKE, "{}");
  runUntil([t0] { return whenMood(Mood::Listening, t0) && moodIs(Mood::Idle); }, 12000);
  CHECK(srv.voiceCalls == 0, "fan noise was taken for speech");
  runFor(1000);
  t0 = sim::nowMs();
  sim::mqttInject(TOPIC_WAKE, "{}");
  sim::micSpeech(2000, 0.15f, 500);
  runUntil([] { return srv.voiceCalls >= 1 && moodIs(Mood::Idle); }, 20000);
  CHECK(srv.voiceCalls == 1, "%d", srv.voiceCalls);
  uint64_t tThink = whenMood(Mood::Thinking, t0);
  CHECK(tThink && NEAR(tThink, t0 + 2500 + VAD_SILENCE_MS, 200), "stopped %lld ms after speech ended",
        (long long)tThink - (long long)(t0 + 2500));
}

// The button: hold to talk, tap does nothing, 8 s limit.
static void t_push_to_talk() {
  boot();
  runFor(2000);
  uint64_t pk0 = sim::udpPackets;
  press(3000);
  sim::micSpeech(2500, 0.08f, 200);
  runUntil([] { return srv.voiceCalls == 1 && moodIs(Mood::Idle); }, 20000);
  CHECK(srv.voiceCalls == 1, "%d", srv.voiceCalls);
  WavInfo w = parseWav(srv.lastVoice.body);
  CHECK(w.ok && NEAR(w.seconds(), 2.9, 0.15), "recording %.2f s", w.seconds());
  CHECK(w.rms(0.5, 2.2) > 0.04, "speech missing (rms %.3f)", w.rms(0.5, 2.2));
  CHECK(sim::udpPackets - pk0 <= 2, "streamed while talking");

  press(150);   // a tap
  runFor(2000);
  CHECK(srv.voiceCalls == 1 && moodIs(Mood::Idle), "a tap must not send anything");

  press(10000);
  runUntil([] { return srv.voiceCalls == 2 && moodIs(Mood::Idle); }, 30000);
  CHECK(srv.voiceCalls == 2, "%d", srv.voiceCalls);
  CHECK(srv.lastVoice.body.size() == 44 + (size_t)MAX_RECORD_SECONDS * MIC_SAMPLE_RATE * 2, "%zu bytes",
        srv.lastVoice.body.size());
  CHECK(sim::mqttOut.empty() || countOut(TOPIC_EVENT) == 0, "no event expected");
}

// Reminders pushed by n8n over MQTT.
static void t_reminder() {
  boot();
  runFor(2000);
  const std::string text = "Call the bank about the home loan documents";
  shotWhen(Mood::Alert, 300, "08-reminder");
  size_t p0 = sim::plays.size();
  CHECK(sim::mqttInject(TOPIC_NOTIFY, notice(text)), "not deliverable");
  CHECK(runUntil([] { return moodIs(Mood::Alert); }, 3000), "no alert");
  CHECK(srv.sayCalls == 1 && !srv.said.empty() && srv.said.back() == text, "spoken text: '%s'",
        srv.said.empty() ? "" : srv.said.back().c_str());
  CHECK(sim::plays.size() == p0 + 2, "chime + speech, got %zu", sim::plays.size() - p0);
  if (sim::plays.size() == p0 + 2) CHECK(NEAR(pitch(sim::plays[p0 + 1]), 330, 10), "speech %.0f Hz", pitch(sim::plays[p0 + 1]));
  uint64_t pk = sim::udpPackets;
  sim::mqttInject(TOPIC_WAKE, "{}");   // a wake word during a reminder is ignored
  runFor(3000);
  CHECK(sim::udpPackets == pk, "must not stream audio while a reminder is showing");
  CHECK(moodIs(Mood::Alert), "reminder still showing");
  press(120);
  CHECK(runUntil([] { return moodIs(Mood::Idle); }, 1000), "tap did not dismiss");
  const sim::MqttMsg* ev = lastOut(TOPIC_EVENT);
  CHECK(ev && ev->payload == "{\"type\":\"reminder_ack\",\"text\":\"" + text + "\"}", "%s", ev ? ev->payload.c_str() : "none");
  runFor(1500);
  CHECK(moodIs(Mood::Idle) && srv.voiceCalls == 0, "the stale wake word must not start listening");

  // ignored reminder: goes away by itself, no acknowledgement
  int events = countOut(TOPIC_EVENT);
  sim::mqttInject(TOPIC_NOTIFY, notice("Stretch your legs", false, "Routine"));
  runUntil([] { return moodIs(Mood::Alert); }, 3000);
  CHECK(srv.sayCalls == 1, "speak:false must stay silent");
  uint64_t t1 = sim::nowMs();
  runUntil([] { return moodIs(Mood::Idle); }, 130000);
  CHECK(NEAR(sim::nowMs() - t1, ALERT_TIMEOUT_S * 1000, 1500), "auto-dismiss after %llu ms", sim::nowMs() - t1);
  CHECK(countOut(TOPIC_EVENT) == events, "no acknowledgement for an ignored reminder");

  // junk is ignored
  sim::mqttInject(TOPIC_NOTIFY, "this is not json");
  sim::mqttInject(TOPIC_NOTIFY, "{\"title\":\"No text\"}");
  runFor(1500);
  CHECK(moodIs(Mood::Idle), "junk payload raised an alert");

  // five at once (n8n fires everything due in the same minute): all five are shown
  for (int i = 1; i <= 5; i++) sim::mqttInject(TOPIC_NOTIFY, notice("Task number " + std::to_string(i), false));
  int shown = 0;
  for (int i = 0; i < 5; i++) {
    if (!runUntil([] { return moodIs(Mood::Alert); }, 2000)) break;
    shown++;
    press(120);
    runUntil([] { return moodIs(Mood::Idle); }, 1000);
  }
  CHECK(shown == 5, "only %d of 5 reminders were shown", shown);

  // long text wraps on the card
  shots.push_back({Mood::Alert, 300, "09-reminder-long", false});
  sim::mqttInject(TOPIC_NOTIFY, notice("Good morning Alice. Today in Mumbai it's 19 to 28 degrees. You have 2 reminders: "
                                       "call the bank at 17:00, stretch at 21:00.", false, "Morning brief"));
  shots.push_back({Mood::Alert, 3800, "09-reminder-long-page2", false});
  shots.push_back({Mood::Alert, 7300, "09-reminder-long-page3", false});
  runUntil([] { return moodIs(Mood::Alert); }, 2000);
  runFor(500);
  CHECK(sim::pixelsOn(0, 14, 127, 50) > 250, "wrapped text missing");
  int page1 = sim::pixelsOn(0, 14, 127, 50);
  bool hintClear = true;   // the "tap = done" line must not sit on top of the text
  for (int k = 0; k < 40; k++) { runFor(100); if (sim::pixelsOn(0, 51, 127, 54) != 0) hintClear = false; }
  CHECK(hintClear, "text and the tap hint overlap");
  CHECK(sim::pixelsOn(0, 14, 127, 50) != page1, "long text did not move on to page 2");
  runFor(4000);
}

// Hourly water break, on the device's own clock.
static void t_water() {
  boot(9, 17, 0);
  shotWhen(Mood::Water, 200, "10-water-a");
  shotWhen(Mood::Water, 900, "10-water-b");
  shotWhen(Mood::Water, 1700, "10-water-c");
  CHECK(runUntil([] { return moodIs(Mood::Water); }, 61 * 60 * 1000), "no water reminder within 61 min");
  CHECK(clockNow() >= "10:17:00" && clockNow() <= "10:17:04", "first one at %s", clockNow().c_str());
  CHECK(!srv.said.empty() && srv.said.back() == "Hey " USER_NAME ", time for a water break.", "said '%s'",
        srv.said.empty() ? "" : srv.said.back().c_str());
  size_t p = sim::plays.size();
  runFor(WATER_RECHIME_MIN * 60 * 1000 + 2000);
  CHECK(sim::plays.size() == p + 1 && moodIs(Mood::Water), "second chime after %d min (%zu new bursts)", WATER_RECHIME_MIN,
        sim::plays.size() - p);
  press(120);
  CHECK(runUntil([] { return moodIs(Mood::Idle); }, 1000), "tap did not dismiss");
  const sim::MqttMsg* ev = lastOut(TOPIC_EVENT);
  CHECK(ev && ev->payload == "{\"type\":\"water_ack\"}", "%s", ev ? ev->payload.c_str() : "none");

  CHECK(runUntil([] { return moodIs(Mood::Water); }, 60 * 60 * 1000), "no second reminder");
  CHECK(clockNow() >= "11:17:00" && clockNow() <= "11:17:04", "second one at %s (1 h after the first)", clockNow().c_str());
  uint64_t t1 = sim::nowMs();
  runUntil([] { return moodIs(Mood::Idle); }, 11 * 60 * 1000);
  CHECK(NEAR(sim::nowMs() - t1, WATER_ALERT_MAX_MIN * 60 * 1000, 3000), "cleared after %llu s", (sim::nowMs() - t1) / 1000);
  CHECK(countOut(TOPIC_EVENT, "water_ack") == 1, "an ignored reminder must not be logged as a glass");
}

// 26 simulated hours: every hour 07:00-22:00, silent 23:00-07:00.
static void t_water_day() {
  sim::serialEcho = false;
  sim::setRender(false);
  boot(6, 30, 0);
  uint64_t pkNightA = 0, pkNightB = 0, pkDayA = 0, pkDayB = 0;
  auto atClock = [](int h, int m) { return (uint64_t)((h * 60 + m) - (6 * 60 + 30)) * 60000; };
  sim::at(atClock(12, 20), [&] { pkDayA = sim::udpPackets; });
  sim::at(atClock(12, 50), [&] { pkDayB = sim::udpPackets; });
  sim::at(atClock(23, 10), [&] { pkNightA = sim::udpPackets; });
  sim::at(atClock(24 + 6, 50), [&] { pkNightB = sim::udpPackets; });
  runFor(26 * 3600 * 1000);

  std::vector<std::string> times;
  for (auto& s : trace)
    if (s.m == Mood::Water) times.push_back(clockOf(s.wall));
  std::string all;
  for (auto& t : times) all += t.substr(0, 5) + " ";
  printf("  water reminders at: %s\n", all.c_str());
  CHECK(times.size() == 18, "%zu reminders in 26 h (want 16 on day one + 07:00 and 08:00 on day two)", times.size());
  bool onHour = true, awake = true;
  for (auto& t : times) {
    int h = atoi(t.substr(0, 2).c_str());
    if (t.substr(3, 2) != "00" || t.substr(6, 2) > "03") onHour = false;
    if (h < WAKE_HOUR || h >= SLEEP_HOUR) awake = false;
  }
  CHECK(onHour, "not on the hour: %s", all.c_str());
  CHECK(awake, "a reminder fired during sleep hours: %s", all.c_str());
  if (times.size() >= 17) CHECK(times[0].substr(0, 5) == "07:00" && times[15].substr(0, 5) == "22:00" && times[16].substr(0, 5) == "07:00",
                                "first %s, 16th %s, 17th %s", times[0].c_str(), times[15].c_str(), times[16].c_str());
  CHECK(srv.sayCalls == (int)times.size(), "%d spoken", srv.sayCalls);
  CHECK(pkNightB == pkNightA, "streamed %llu audio packets during the night", pkNightB - pkNightA);
  CHECK(pkDayB - pkDayA > 50000, "day stream: %llu packets in 30 min", pkDayB - pkDayA);
  CHECK(countOut(TOPIC_EVENT) == 0, "nothing was acknowledged");
  CHECK(countOut(TOPIC_STATUS, "\"online\":true") > 1400, "status messages: %d", countOut(TOPIC_STATUS, "\"online\":true"));
}

// Night: dim sleepy face, no listening, but the button and reminders still work.
static void t_night() {
  boot(22, 58, 30);
  runFor(60000);
  CHECK(sim::contrast != 1, "dimmed before %d:00", SLEEP_HOUR);
  uint64_t pk = sim::udpPackets;
  runFor(5000);
  CHECK(sim::udpPackets > pk, "should still be listening at 22:59");
  runFor(90000);
  sim::screenshot("11-night");
  CHECK(sim::contrast == 1, "screen not dimmed at %s (contrast %d)", clockNow().c_str(), sim::contrast);
  pk = sim::udpPackets;
  runFor(10000);
  CHECK(sim::udpPackets == pk, "still streaming audio at night");
  const sim::MqttMsg* st = lastOut(TOPIC_STATUS);
  CHECK(st && st->payload.find("\"listening\":false") != std::string::npos, "%s", st ? st->payload.c_str() : "none");

  press(2500);
  sim::micSpeech(2000, 0.08f, 200);
  runUntil([] { return srv.voiceCalls == 1 && moodIs(Mood::Idle); }, 20000);
  CHECK(srv.voiceCalls == 1, "the button must work at night");

  sim::mqttInject(TOPIC_NOTIFY, notice("Take your medicine", false));
  runUntil([] { return moodIs(Mood::Alert); }, 3000);
  runFor(300);
  CHECK(moodIs(Mood::Alert) && sim::contrast == 200, "a reminder at night shows at full brightness (contrast %d)", sim::contrast);
  press(120);
  runUntil([] { return moodIs(Mood::Idle); }, 1000);
  runFor(300);
  CHECK(sim::contrast == 1, "dims again afterwards");
  runFor(2 * 3600 * 1000);
  CHECK(countMood(Mood::Water) == 0, "water reminder at night");
}

// No internet time yet: clock shows --:-- and water still comes after an hour of uptime.
static void t_no_clock() {
  sim::setNtp(false);
  boot();
  runFor(3000);
  sim::screenshot("12-no-clock");
  CHECK(runUntil([] { return moodIs(Mood::Water); }, 62 * 60 * 1000), "no water reminder without a clock");
  CHECK(NEAR(sim::nowMs(), WATER_INTERVAL_MIN * 60000, 6000), "after %llu s of uptime", sim::nowMs() / 1000);
}

// Battery gauge and the low-battery warning.
static void t_battery() {
  boot(9, 17, 0, 3.40f);
  shotWhen(Mood::Alert, 300, "13-battery-low");
  CHECK(runUntil([] { return moodIs(Mood::Alert); }, 3000), "no low-battery warning at 3.40 V");
  CHECK(srv.sayCalls == 0, "battery warning is silent");
  runFor(500);
  press(120);
  runUntil([] { return moodIs(Mood::Idle); }, 1000);
  uint64_t t0 = sim::nowMs();
  runFor(5 * 60 * 1000);
  CHECK(countMood(Mood::Alert, t0) == 0, "warned twice");
  sim::setBatteryVolts(4.0f);
  runFor(31000);
  sim::setBatteryVolts(3.40f);
  CHECK(runUntil([] { return moodIs(Mood::Alert); }, 35000), "should warn again after a recharge");
  press(120);
  runUntil([] { return moodIs(Mood::Idle); }, 1000);

  const struct { float v; int pct; } curve[] = {{4.20f, 100}, {4.15f, 100}, {3.90f, 70}, {3.70f, 30}, {3.60f, 10}, {3.30f, 0}, {3.00f, 0}};
  for (auto& c : curve) {
    sim::setBatteryVolts(c.v);
    runFor(61000);
    if (moodIs(Mood::Alert)) { press(120); runUntil([] { return moodIs(Mood::Idle); }, 1000); runFor(61000); }
    const sim::MqttMsg* st = lastOut(TOPIC_STATUS);
    int got = -99;
    if (st) sscanf(strstr(st->payload.c_str(), "\"battery\":") + 10, "%d", &got);
    CHECK(abs(got - c.pct) <= 1, "%.2f V reads %d %% (want %d)", c.v, got, c.pct);
  }
  sim::setBatteryVolts(-1);   // USB only, no cell
  runFor(61000);
  const sim::MqttMsg* st = lastOut(TOPIC_STATUS);
  CHECK(st && st->payload.find("\"battery\":-1") != std::string::npos, "%s", st ? st->payload.c_str() : "none");
  CHECK(sim::pixelsOn(105, 55, 127, 63) == 0, "battery icon shown with no battery");
}

// Things going wrong: every failure shows an error and the device recovers.
static void t_errors() {
  boot();
  runFor(2000);
  auto talk = [] { press(2000); sim::micSpeech(1500, 0.08f, 200); };
  auto errorSeen = [](uint64_t from, const char* text) {
    return whenMood(Mood::Error, from) != 0 && sim::serialLog.find(std::string("[error] ") + text) != std::string::npos;
  };

  // (a) Wi-Fi is down
  sim::setWifi(false);
  runFor(1000);
  uint64_t t0 = sim::nowMs();
  size_t p0 = sim::plays.size();
  shotWhen(Mood::Error, 500, "14-error");
  talk();
  runUntil([t0] { return whenMood(Mood::Error, t0) && moodIs(Mood::Idle); }, 15000);
  CHECK(errorSeen(t0, "No Wi-Fi"), "no 'No Wi-Fi' error");
  CHECK(srv.voiceCalls == 0, "tried to send without Wi-Fi");
  CHECK(sim::plays.size() == p0 + 1 && NEAR(pitch(sim::plays.back()), 220, 10), "error tone");
  CHECK(!sim::pixel(100, 59) && sim::pixelsOn(97, 56, 103, 62) == 0, "connectivity dot should be gone");
  sim::setWifi(true);
  runFor(12000);
  CHECK(sim::pixel(100, 59), "Wi-Fi + MQTT did not come back");

  // (b) n8n workflow error
  srv.voiceStatus = 500;
  t0 = sim::nowMs();
  talk();
  runUntil([t0] { return whenMood(Mood::Error, t0) && moodIs(Mood::Idle); }, 15000);
  CHECK(errorSeen(t0, "HTTP 500"), "no 'HTTP 500' error");
  srv.voiceStatus = 200;

  // (c) answer takes longer than the device waits
  srv.voiceDelayMs = VOICE_TIMEOUT_MS + 5000;
  t0 = sim::nowMs();
  talk();
  runUntil([t0] { return whenMood(Mood::Error, t0) && moodIs(Mood::Idle); }, 90000);
  CHECK(errorSeen(t0, "read Timeout"), "no timeout error");
  srv.voiceDelayMs = 2500;

  // (d) text-to-speech failed: n8n answers with text only, which is shown
  srv.textOnly = true;
  srv.replyText = "The speech service is down, but I heard you.";
  t0 = sim::nowMs();
  p0 = sim::plays.size();
  shotWhen(Mood::Speaking, 2500, "15-text-only-reply");
  talk();
  runUntil([t0] { return whenMood(Mood::Speaking, t0) && moodIs(Mood::Idle); }, 20000);
  CHECK(whenMood(Mood::Speaking, t0) && sim::plays.size() == p0, "text-only reply: shown, nothing played");
  CHECK(sim::serialLog.find("[voice] reply: The speech service is down") != std::string::npos, "reply text lost");
  CHECK(whenMood(Mood::Error, t0) == 0, "text-only reply is not an error");
  srv.textOnly = false;

  // (e) reply is not audio at all
  srv.replyWav = "<html>502 Bad Gateway</html>";
  t0 = sim::nowMs();
  talk();
  runUntil([t0] { return whenMood(Mood::Speaking, t0) && moodIs(Mood::Idle); }, 20000);
  CHECK(moodIs(Mood::Idle) && sim::serialLog.find("[audio] not a WAV file") != std::string::npos, "bad audio not handled");
  srv.replyWav.clear();

  // (f) spoken reminder when text-to-speech is down: still shown and chimed
  srv.sayStatus = 500;
  sim::mqttInject(TOPIC_NOTIFY, notice("Stand-up call"));
  CHECK(runUntil([] { return moodIs(Mood::Alert); }, 3000), "reminder lost when TTS is down");
  press(120);
  runUntil([] { return moodIs(Mood::Idle); }, 1000);
  srv.sayStatus = 200;

  // (g) broker down: face shows Wi-Fi only; local features keep working; it reconnects
  sim::mqttBrokerUp = false;
  runFor(50000);
  CHECK(!sim::pixel(100, 59) && sim::pixelsOn(97, 56, 103, 62) > 6, "hollow dot expected when MQTT is down");
  t0 = sim::nowMs();
  talk();
  runUntil([] { return srv.voiceCalls >= 5 && moodIs(Mood::Idle); }, 20000);
  CHECK(whenMood(Mood::Speaking, t0) != 0, "voice must work without MQTT");
  sim::mqttBrokerUp = true;
  runFor(8000);
  CHECK(sim::mqttInject(TOPIC_NOTIFY, notice("Back online", false)), "not resubscribed after reconnect");
  CHECK(runUntil([] { return moodIs(Mood::Alert); }, 3000), "no alert after reconnect");

  // (h) wrong device key
  // (covered by the fake server: a wrong X-DeskBuddy-Key gets 403, so every 200 above proves the header)
}

// Reply audio in other shapes: stereo, other sample rates, extra chunks, streamed sizes.
static void t_wav_formats() {
  boot();
  runFor(2000);
  struct Case { const char* name; std::string wav; double secs; double hz; uint32_t rate; };
  std::vector<Case> cases = {
      {"stereo 22.05 kHz", toneWav(1.0, 22050, 2, 500, 0.5), 1.0, 500, 22050},
      {"mono 16 kHz with a LIST chunk", toneWav(0.8, 16000, 1, 300, 0.5, false, true), 0.8, 300, 16000},
      {"streamed (size 0xFFFFFFFF) 24 kHz", toneWav(1.5, 24000, 1, 600, 0.5, true), 1.5, 600, 24000},
      {"mono 48 kHz", toneWav(0.5, 48000, 1, 1000, 0.5), 0.5, 1000, 48000},
  };
  int n = 0;
  for (auto& c : cases) {
    srv.replyWav = c.wav;
    n++;
    size_t p0 = sim::plays.size();
    press(1500);
    sim::micSpeech(1200, 0.08f, 100);
    runUntil([n] { return srv.voiceCalls == n && moodIs(Mood::Idle); }, 20000);
    CHECK(sim::plays.size() == p0 + 1, "%s: nothing played", c.name);
    if (sim::plays.size() == p0 + 1) {
      auto& p = sim::plays.back();
      double tail = 1536.0 / c.rate;   // the silence pushed after every clip
      CHECK(p.rate == c.rate && NEAR(p.seconds(), c.secs + tail, 0.03) && NEAR(pitch(p), c.hz, c.hz * 0.03),
            "%s: played %.2f s of %.0f Hz at %u Hz", c.name, p.seconds(), pitch(p), p.rate);
    }
  }
  // 8-bit audio is refused cleanly
  std::string bad = toneWav(0.5, 24000, 1, 440, 0.5);
  bad[34] = 8;
  srv.replyWav = bad;
  size_t p0 = sim::plays.size();
  press(1500);
  sim::micSpeech(1200, 0.08f, 100);
  runUntil([n] { return srv.voiceCalls == n + 1 && moodIs(Mood::Idle); }, 20000);
  CHECK(sim::plays.size() == p0 && sim::serialLog.find("unsupported WAV") != std::string::npos, "8-bit WAV not refused");
}

// Reminders must survive slow replies and short network drops.
static void t_mqtt_reliability() {
  boot();
  runFor(2000);
  auto talk = [] { press(2000); sim::micSpeech(1500, 0.08f, 200); };

  // reminder published 20 s into a 30 s answer
  srv.voiceDelayMs = 30000;
  talk();
  bool sentA = false;
  sim::after(22000, [&] { sentA = sim::mqttInject(TOPIC_NOTIFY, notice("During a slow answer", false), 1); });
  runUntil([] { return srv.voiceCalls == 1 && moodIs(Mood::Idle); }, 60000);
  CHECK(sentA, "broker could not hand over the reminder");
  CHECK(runUntil([] { return moodIs(Mood::Alert); }, 5000), "reminder during a 30 s answer was lost");
  press(120);
  runUntil([] { return moodIs(Mood::Idle); }, 1000);

  // reminder published 52 s into a 58 s answer: the broker has dropped the idle session by then
  srv.voiceDelayMs = 58000;
  talk();
  bool sentB = false;
  sim::after(54000, [&] { sentB = sim::mqttInject(TOPIC_NOTIFY, notice("After the session dropped", false), 1); });
  runUntil([] { return srv.voiceCalls == 2 && moodIs(Mood::Idle); }, 90000);
  CHECK(sentB, "broker threw the reminder away (no stored session)");
  CHECK(runUntil([] { return moodIs(Mood::Alert); }, 10000), "reminder during a 58 s answer was lost");
  press(120);
  runUntil([] { return moodIs(Mood::Idle); }, 1000);
  srv.voiceDelayMs = 2500;

  // Wi-Fi drops for two minutes; a reminder is due meanwhile
  sim::setWifi(false);
  sim::mqttBrokerUp = false;   // the device cannot reach it
  runFor(60000);
  sim::mqttBrokerUp = true;    // broker itself is fine; only the device is away
  bool sentC = sim::mqttInject(TOPIC_NOTIFY, notice("While Wi-Fi was down", false), 1);
  sim::mqttBrokerUp = false;
  runFor(60000);
  sim::setWifi(true);
  sim::mqttBrokerUp = true;
  CHECK(sentC, "broker threw the reminder away while the device was offline");
  CHECK(runUntil([] { return moodIs(Mood::Alert); }, 20000), "reminder due during a Wi-Fi drop was lost");
}

// Text that does not fit, and non-ASCII characters from the LLM.
static void t_display_text() {
  boot();
  runFor(2000);
  srv.replyText = "Tomorrow looks rainy in Mumbai, around 21 to 26 degrees, so carry an umbrella when you step out.";
  srv.replyWav = toneWav(6.0, 24000, 1, 440, 0.4);
  shotWhen(Mood::Speaking, 500, "16-caption-start");
  shotWhen(Mood::Speaking, 4000, "16-caption-scrolled");
  press(1500);
  sim::micSpeech(1200, 0.08f, 100);
  runUntil([] { return srv.voiceCalls == 1 && moodIs(Mood::Idle); }, 30000);
  CHECK(countMood(Mood::Speaking) == 1, "long caption");

  // curly quotes, dashes and a degree sign, as LLMs like to write them (UTF-8)
  srv.replyText = "It\xE2\x80\x99s 27\xC2\xB0""C \xE2\x80\x94 caf\xC3\xA9 time";
  srv.replyWav = toneWav(2.0, 24000, 1, 440, 0.4);
  bool grabbed = false;
  int width = 0, left = 0, right = 0;
  sim::after(1500 + 2500 + 1000, [&] {   // in the middle of the reply
    grabbed = moodIs(Mood::Speaking);
    int x0 = 127, x1 = 0;
    for (int x = 0; x < 128; x++)
      if (sim::pixelsOn(x, 52, x, 63)) { x0 = std::min(x0, x); x1 = std::max(x1, x); }
    width = x1 - x0 + 1;
    left = x0;
    right = x1;
    sim::screenshot("17-caption-utf8");
  });
  press(1500);
  sim::micSpeech(1200, 0.08f, 100);
  runUntil([] { return srv.voiceCalls == 2 && moodIs(Mood::Idle); }, 30000);
  // "It's 27°C - café time" is 21 characters of 6 px = 126 px, so it fits and sits centred.
  // Raw UTF-8 bytes would be 27 glyphs: too wide, so it would scroll and touch the screen edge.
  CHECK(grabbed && width >= 110 && left >= 1 && right <= 126, "caption spans x=%d..%d (UTF-8 drawn as garbage?)", left, right);
}

int main(int argc, char** argv) {
  const std::vector<std::pair<std::string, std::function<void()>>> all = {
      {"boot_idle", t_boot_idle},       {"wake_voice", t_wake_voice},   {"wake_silence", t_wake_silence},
      {"wake_late_speech", t_wake_late_speech}, {"wake_long", t_wake_long}, {"noisy_room", t_noisy_room},
      {"push_to_talk", t_push_to_talk}, {"reminder", t_reminder},       {"water", t_water},
      {"water_day", t_water_day},       {"night", t_night},             {"no_clock", t_no_clock},
      {"battery", t_battery},           {"errors", t_errors},           {"wav_formats", t_wav_formats},
      {"mqtt_reliability", t_mqtt_reliability}, {"display_text", t_display_text},
  };
  if (argc < 2) {
    for (auto& t : all) printf("%s\n", t.first.c_str());
    return 0;
  }
  if (argc > 2) sim::outDir = argv[2];
  if (getenv("SIM_QUIET")) sim::serialEcho = false;
  for (auto& t : all)
    if (t.first == argv[1]) {
      t.second();
      printf("%s %s: %d checks, %d failed\n", failures ? "FAILED" : "ok    ", argv[1], checks, failures);
      fflush(stdout);
      _exit(failures ? 1 : 0);   // the display task thread is parked forever; skip normal teardown
    }
  printf("unknown scenario %s\n", argv[1]);
  return 2;
}
