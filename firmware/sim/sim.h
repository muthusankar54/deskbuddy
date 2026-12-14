#pragma once
// DeskBuddy desktop simulator: the "board" the firmware runs on during tests.
// Tests script the inputs (clock, button, battery, microphone, network) and
// read the outputs (screen frames, speaker audio, MQTT and HTTP traffic).
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace sim {
// ---------------- clock ----------------
// Offline tests use a virtual clock: delay(), audio I/O and fake HTTP move it,
// so a whole day runs in seconds. Live tests follow the wall clock.
extern bool realtime;
uint64_t nowMs();                                     // ms since "boot"
void advance(uint32_t ms);                            // runs due events and display frames
void at(uint64_t ms, std::function<void()> fn);       // run fn at an absolute sim time
void after(uint32_t ms, std::function<void()> fn);    // ... or this long from now
void setWallClock(int y, int mo, int d, int h, int mi, int s);   // local time right now
void setNtp(bool synced);                             // false = clock not set yet (time() ~ 0)
void setRender(bool on);                              // skip display frames in very long runs

// ---------------- board inputs ----------------
void setButton(bool down);
void setBatteryVolts(float v);                        // < 0 = nothing connected
void setWifi(bool up);
extern bool wifiSleep;                                // last WiFi.setSleep() value
extern bool serialEcho;                               // print the device's Serial output
extern std::string serialLog;                         // ... and keep it for checks

// ---------------- microphone ----------------
void micSay(const std::vector<int16_t>& pcm, uint32_t inMs = 0);   // 16 kHz mono, starts inMs from now
void micSpeech(uint32_t ms, float rms = 0.08f, uint32_t inMs = 0); // synthetic "voice"
void micNoise(float rms);                             // room noise floor (0..1)
uint64_t micEndsAtMs();                               // when the last queued speech finishes
extern float echoGain;                                // how loudly the mic hears the speaker (0 = not at all)

// ---------------- speaker ----------------
struct Play {                                         // one amp-on .. amp-off burst
  uint64_t t = 0;
  uint32_t rate = 0;
  std::vector<int16_t> pcm;                           // left channel
  float seconds() const { return rate ? (float)pcm.size() / rate : 0; }
  float peak() const;
  float mainHz() const;                               // dominant pitch (zero-crossing estimate)
};
extern std::vector<Play> plays;
bool saveWav(const std::string& path, const std::vector<int16_t>& pcm, uint32_t rate);
bool loadWav(const std::string& path, std::vector<int16_t>& pcm, uint32_t& rate);
std::vector<int16_t> resampleTo16k(const std::vector<int16_t>& pcm, uint32_t rate);

// ---------------- display ----------------
extern uint32_t frames;                               // frames sent so far
extern int contrast;                                  // last setContrast() value
extern std::string outDir;
bool pixel(int x, int y);
int pixelsOn(int x0 = 0, int y0 = 0, int x1 = 127, int y1 = 63);
void screenshot(const std::string& name);             // writes outDir/name.pbm

// ---------------- network ----------------
struct HttpReq {
  std::string method, url, body;
  std::map<std::string, std::string> headers;
};
struct HttpResp {
  int status = 200;
  std::map<std::string, std::string> headers;
  std::string body;
  uint32_t delayMs = 0;                               // how long the server "thinks"
  bool chunked = false;                               // no Content-Length
};
extern std::function<HttpResp(const HttpReq&)> httpHandler;   // set = HTTP is faked
extern std::vector<HttpReq> httpLog;

struct MqttMsg {
  uint64_t t;
  std::string topic, payload;
  bool retain;
};
extern bool liveNet;                                  // true = UDP really goes out
// Fake broker (offline build). It keeps a session alive for 1.5 x keep-alive
// after it last heard from the device, like a real broker.
extern bool mqttBrokerUp;                             // broker reachable?
extern uint64_t mqttAliveUntil;                       // session is dropped after this time
extern bool mqttPersistent;                           // device asked to keep its session (cleanSession = false)
extern std::set<std::string> mqttSubs;                // device subscriptions
extern int mqttDropped;                               // messages nobody could be given
extern std::vector<MqttMsg> mqttOut;                  // what the device published
extern std::vector<MqttMsg> mqttPending;              // on their way to the device
// Someone publishes to the broker. Returns false if the message is lost
// (not subscribed, or session gone and not queued: only QoS 1+ is queued).
bool mqttInject(const std::string& topic, const std::string& payload, int qos = 0);
extern uint64_t udpPackets, udpBytes;
}   // namespace sim
