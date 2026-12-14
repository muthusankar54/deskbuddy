#include "net.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiUdp.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include "config.h"

static WiFiClient mqttSock;
static PubSubClient mqtt(mqttSock);
static NotifyFn notifyCb = nullptr;
static uint32_t lastWifiTry = 0, lastMqttTry = 0;
static WiFiUDP udp;
static IPAddress wakeIp;
static bool wakeIpOk = false;
static volatile bool wakeFlag = false;

// --------------------------------------------------------------- PSRAM sink
// HTTPClient::writeToStream() decodes chunked transfer for us; this Stream
// just collects the body into a growing PSRAM buffer.
class PsramSink : public Stream {
 public:
  uint8_t* buf = nullptr;
  size_t len = 0, cap = 0;
  bool oom = false;
  void reserve(size_t n) {
    if (n <= cap) return;
    uint8_t* nb = (uint8_t*)ps_realloc(buf, n);
    if (!nb) { oom = true; return; }
    buf = nb; cap = n;
  }
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* d, size_t n) override {
    if (len + n > cap) reserve(max(cap * 2, len + n + 32 * 1024));
    if (oom) return 0;
    memcpy(buf + len, d, n); len += n;
    return n;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
};

static String urlDecode(const String& s) {
  String out; out.reserve(s.length());
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '%' && i + 2 < s.length()) {
      out += (char)strtol(s.substring(i + 1, i + 3).c_str(), nullptr, 16);
      i += 2;
    } else if (c == '+') out += ' ';
    else out += c;
  }
  return out;
}

static String urlEncode(const char* s) {
  String out;
  const char* hex = "0123456789ABCDEF";
  for (; *s; s++) {
    uint8_t c = *s;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out;
}

// --------------------------------------------------------------- Wi-Fi / MQTT
static void onMqtt(char* topic, byte* payload, unsigned int len) {
  if (!strcmp(topic, TOPIC_WAKE)) { wakeFlag = true; return; }
  if (notifyCb) notifyCb((const char*)payload, len);
}

static void connectWifi() {
  if (WiFi.status() == WL_CONNECTED) return;
  if (millis() - lastWifiTry < 10000 && lastWifiTry) return;
  lastWifiTry = millis();
  Serial.printf("[wifi] connecting to %s\n", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  // Modem sleep saves ~60 mA but adds jitter to the constant wake-word audio stream
  WiFi.setSleep(!WAKE_WORD_ENABLED);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

static void connectMqtt() {
  if (WiFi.status() != WL_CONNECTED || mqtt.connected()) return;
  if (millis() - lastMqttTry < 5000 && lastMqttTry) return;
  lastMqttTry = millis();
  // cleanSession = false: the broker keeps our subscriptions and holds QoS 1 reminders
  // that come due while we are away (a slow answer, a Wi-Fi drop, a reboot).
  bool ok = strlen(MQTT_USER)
                ? mqtt.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASS, TOPIC_STATUS, 1, true, "{\"online\":false}", false)
                : mqtt.connect(MQTT_CLIENT_ID, nullptr, nullptr, TOPIC_STATUS, 1, true, "{\"online\":false}", false);
  if (ok) {
    mqtt.subscribe(TOPIC_NOTIFY, 1);
    mqtt.subscribe(TOPIC_WAKE, 0);
    mqtt.publish(TOPIC_STATUS, "{\"online\":true}", true);   // replaces the "offline" last will straight away
    Serial.println("[mqtt] connected");
  } else {
    Serial.printf("[mqtt] failed rc=%d\n", mqtt.state());
  }
}

void net::begin(NotifyFn onNotify) {
  notifyCb = onNotify;
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqtt);
  mqtt.setBufferSize(1024);
  mqtt.setSocketTimeout(3);
  mqtt.setKeepAlive(30);
  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  wakeIpOk = wakeIp.fromString(WAKE_HOST);   // IP avoids a DNS lookup per packet
  connectWifi();
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(200);
  if (WiFi.status() == WL_CONNECTED)
    Serial.printf("[wifi] ip %s rssi %d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
}

void net::loop() {
  connectWifi();
  connectMqtt();
  mqtt.loop();
}

bool net::wifiOk() { return WiFi.status() == WL_CONNECTED; }
bool net::mqttOk() { return mqtt.connected(); }
bool net::timeOk() { return time(nullptr) > 1700000000; }

void net::publish(const char* topic, const char* payload, bool retain) {
  if (mqtt.connected()) mqtt.publish(topic, payload, retain);
}

void net::streamAudio(const int16_t* pcm, size_t samples) {
  if (WiFi.status() != WL_CONNECTED || !samples) return;
  int ok = wakeIpOk ? udp.beginPacket(wakeIp, WAKE_PORT) : udp.beginPacket(WAKE_HOST, WAKE_PORT);
  if (!ok) return;
  udp.write((const uint8_t*)pcm, samples * 2);   // 512 samples = 1024 bytes, fits one packet
  udp.endPacket();
}

bool net::takeWake() {
  bool w = wakeFlag;
  wakeFlag = false;
  return w;
}
void net::clearWake() { wakeFlag = false; }

// --------------------------------------------------------------- HTTP
static net::Reply readReply(HTTPClient& http, int code) {
  net::Reply r;
  r.status = code;
  if (code <= 0) { r.error = http.errorToString(code); return r; }

  r.text = urlDecode(http.header("X-Reply-Text"));
  r.emotion = http.header("X-Emotion");
  String ctype = http.header("Content-Type");

  if (code != 200) {
    r.error = "HTTP " + String(code);
    return r;
  }
  if (ctype.startsWith("application/json")) {
    // workflow answered without audio (e.g. TTS failed): {"reply": "..."}
    JsonDocument doc;
    if (!deserializeJson(doc, http.getString())) {
      if (r.text.isEmpty()) r.text = doc["reply"] | "";
    }
    return r;
  }
  PsramSink sink;
  int size = http.getSize();
  if (size > 0) sink.reserve(size);
  int n = http.writeToStream(&sink);
  if (n < 0 || sink.oom) {
    free(sink.buf);
    r.error = n < 0 ? http.errorToString(n) : "out of memory";
    return r;
  }
  r.wav = sink.buf;
  r.wavLen = sink.len;
  return r;
}

static const char* hdrKeys[] = {"X-Reply-Text", "X-Emotion", "Content-Type"};

net::Reply net::postVoice(const uint8_t* wav, size_t len) {
  HTTPClient http;
  WiFiClient plain;
  WiFiClientSecure tls;
  bool https = String(URL_VOICE).startsWith("https");
  if (https) tls.setInsecure();   // LAN/self-signed. Pin a CA cert for internet-exposed n8n.
  http.begin(https ? (WiFiClient&)tls : plain, URL_VOICE);
  http.setConnectTimeout(5000);
  http.setTimeout(VOICE_TIMEOUT_MS);
  http.collectHeaders(hdrKeys, 3);
  http.addHeader("Content-Type", "audio/wav");
  http.addHeader("X-DeskBuddy-Key", DESKBUDDY_KEY);
  int code = http.sendRequest("POST", (uint8_t*)wav, len);
  Reply r = readReply(http, code);
  http.end();
  return r;
}

net::Reply net::say(const char* text) {
  HTTPClient http;
  WiFiClient plain;
  WiFiClientSecure tls;
  bool https = String(URL_SAY).startsWith("https");
  if (https) tls.setInsecure();
  String url = String(URL_SAY) + "?text=" + urlEncode(text);
  http.begin(https ? (WiFiClient&)tls : plain, url);
  http.setConnectTimeout(5000);
  http.setTimeout(30000);
  http.collectHeaders(hdrKeys, 3);
  http.addHeader("X-DeskBuddy-Key", DESKBUDDY_KEY);
  int code = http.GET();
  Reply r = readReply(http, code);
  http.end();
  return r;
}

bool net::fetchWeather(float& tempC, int& code) {
  if (!wifiOk()) return false;
  WiFiClientSecure tls;
  tls.setInsecure();   // public, read-only data
  HTTPClient http;
  String url = String("https://api.open-meteo.com/v1/forecast?latitude=") + LATITUDE +
               "&longitude=" + LONGITUDE + "&current=temperature_2m,weather_code&timezone=auto";
  http.begin(tls, url);
  http.setTimeout(8000);
  int status = http.GET();
  bool ok = false;
  if (status == 200) {
    JsonDocument doc;
    if (!deserializeJson(doc, http.getStream())) {
      tempC = doc["current"]["temperature_2m"] | NAN;
      code = doc["current"]["weather_code"] | -1;
      ok = !isnan(tempC);
    }
  }
  http.end();
  return ok;
}

const char* net::weatherLabel(int c) {
  if (c == 0) return "Clear";
  if (c <= 3) return "Cloudy";
  if (c == 45 || c == 48) return "Fog";
  if (c >= 51 && c <= 67) return "Rain";
  if (c >= 71 && c <= 77) return "Snow";
  if (c >= 80 && c <= 82) return "Showers";
  if (c >= 95) return "Storm";
  return "";
}
