#pragma once
// In-memory stand-in for PubSubClient talking to a fake broker (offline tests).
// It keeps what matters to the firmware: the broker drops a session it has not
// heard from for 1.5 x keep-alive, messages already sent to the device are
// still read after that, a clean session forgets subscriptions and queued
// messages, and packets larger than the buffer are dropped.
#include <Arduino.h>
#include "../sim.h"

class PubSubClient {
 public:
  typedef void (*Callback)(char*, uint8_t*, unsigned int);
  explicit PubSubClient(Client&) {}
  PubSubClient& setServer(const char*, uint16_t) { return *this; }
  PubSubClient& setCallback(Callback c) { cb = c; return *this; }
  bool setBufferSize(uint16_t n) { bufSize = n; return true; }
  PubSubClient& setSocketTimeout(uint16_t) { return *this; }
  PubSubClient& setKeepAlive(uint16_t s) { keepAlive = s; return *this; }

  bool connect(const char*, const char*, const char*, const char* willTopic, uint8_t, bool, const char* willMessage,
               bool cleanSession = true) {
    if (!sim::mqttBrokerUp) { st = -2; return false; }
    sim::mqttPersistent = !cleanSession;
    if (cleanSession) { sim::mqttSubs.clear(); sim::mqttPending.clear(); }
    willT = willTopic ? willTopic : "";
    willM = willMessage ? willMessage : "";
    up = true;
    st = 0;
    heard();
    return true;
  }
  // Like the real client, this stays true while unread data is waiting.
  bool connected() {
    if (up && sim::mqttPending.empty() && expired()) drop();
    return up;
  }
  int state() { return st; }
  bool subscribe(const char* topic, uint8_t = 0) {
    if (!connected()) return false;
    sim::mqttSubs.insert(topic);
    heard();
    return true;
  }
  bool publish(const char* topic, const char* payload, bool retain = false) {
    if (!connected()) return false;
    if (strlen(topic) + strlen(payload) + 10 > bufSize) return false;
    sim::mqttOut.push_back({sim::nowMs(), topic, payload, retain});
    heard();
    return true;
  }
  bool loop() {
    if (!up) return false;
    std::vector<sim::MqttMsg> q;
    q.swap(sim::mqttPending);
    for (auto& m : q) {
      if (m.payload.size() + m.topic.size() + 10 > bufSize || !cb) continue;
      std::string p = m.payload;
      cb((char*)m.topic.c_str(), (uint8_t*)&p[0], (unsigned)p.size());
    }
    if (expired()) { drop(); return false; }
    heard();   // ping keeps the session alive
    return true;
  }

 private:
  bool expired() { return !sim::mqttBrokerUp || sim::nowMs() > sim::mqttAliveUntil; }
  void heard() { sim::mqttAliveUntil = sim::nowMs() + (uint64_t)keepAlive * 1500; }
  void drop() {
    up = false;
    st = -3;
    if (!willT.empty()) sim::mqttOut.push_back({sim::nowMs(), willT, willM, true});   // broker sends the last will
  }
  Callback cb = nullptr;
  std::string willT, willM;
  bool up = false;
  int st = -1;
  uint16_t bufSize = 256, keepAlive = 15;
};
