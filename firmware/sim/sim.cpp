// DeskBuddy desktop simulator: implements the board (clock, pins, I2S mic and
// speaker, OLED, Wi-Fi, HTTP, UDP) behind the stand-in headers in sim/arduino.
#include "sim.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <driver/i2s.h>
#include "config.h"   // pin map, MIC_SHIFT, TZ_INFO (the sim build reads sim_secrets.h)
#include "u8g2.h"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <random>
#include <thread>

namespace sim {
// =================================================================== clock
bool realtime = false;
static uint64_t vnow = 0;
static const auto realStart = std::chrono::steady_clock::now();
static bool ntpSynced = true;
static time_t wallBase = 0;   // epoch seconds at vnow == 0
static std::multimap<uint64_t, std::function<void()>> events;

static bool renderOn = true, renderStarted = false;
static uint64_t renderWake = 0;
static std::mutex batonMx;
static std::condition_variable batonCv;
static int turn = 0;   // 0 = main thread runs, 1 = display task runs
static thread_local bool isRenderThread = false;

static uint64_t realMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - realStart).count();
}

// Let the display task draw exactly one frame, then take control back.
static void renderOnce() {
  std::unique_lock<std::mutex> lk(batonMx);
  turn = 1;
  batonCv.notify_all();
  batonCv.wait(lk, [] { return turn == 0; });
}

static void runTo(uint64_t target) {
  for (;;) {
    bool evDue = !events.empty() && events.begin()->first <= target;
    bool frDue = renderOn && renderStarted && renderWake <= target;
    if (!evDue && !frDue) break;
    if (evDue && (!frDue || events.begin()->first <= renderWake)) {
      if (events.begin()->first > vnow) vnow = events.begin()->first;
      auto fn = events.begin()->second;
      events.erase(events.begin());
      fn();
    } else {
      if (renderWake > vnow) vnow = renderWake;
      renderOnce();
    }
  }
  if (target > vnow) vnow = target;
}

uint64_t nowMs() {
  if (realtime && !isRenderThread) runTo(realMs());
  return vnow;
}

void advance(uint32_t ms) {
  if (!realtime) { runTo(vnow + ms); return; }
  uint64_t end = realMs() + ms;
  for (;;) {
    uint64_t r = realMs();
    runTo(r);
    if (r >= end) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint64_t>(5, end - r)));
  }
}

void at(uint64_t ms, std::function<void()> fn) { events.emplace(ms, std::move(fn)); }
void after(uint32_t ms, std::function<void()> fn) { at(nowMs() + ms, std::move(fn)); }

static time_t realEpoch() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return tv.tv_sec;
}

void setWallClock(int y, int mo, int d, int h, int mi, int s) {
  setenv("TZ", TZ_INFO, 1);
  tzset();
  struct tm tm = {};
  tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d;
  tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = s; tm.tm_isdst = -1;
  wallBase = mktime(&tm) - (time_t)(nowMs() / 1000);
}
void setNtp(bool synced) { ntpSynced = synced; }
void setRender(bool on) { renderOn = on; if (on) renderWake = vnow; }

static time_t simTime() {
  if (!wallBase) wallBase = realEpoch() - (time_t)(vnow / 1000);
  uint64_t ms = nowMs();
  return ntpSynced ? wallBase + (time_t)(ms / 1000) : (time_t)(ms / 1000);   // unsynced ESP32 clocks start near 0
}

// =================================================================== board inputs
static bool buttonDown = false;
static float battVolts = -1;
static bool wifiUp = true;
bool wifiSleep = false;
bool serialEcho = true;
std::string serialLog;

void setButton(bool down) { buttonDown = down; }
void setBatteryVolts(float v) { battVolts = v; }
void setWifi(bool up) { wifiUp = up; }

// =================================================================== microphone
struct Seg { uint64_t start; std::vector<int16_t> pcm; bool echo; };
static std::vector<Seg> segs;
float echoGain = 0.25f;
static uint64_t echoCursor = 0;
static uint64_t micCursor = 0;   // next sample the driver hands out (16 kHz)
static float noiseRms = 0.003f;
static std::vector<float> noiseTable;

static void initNoise() {
  if (!noiseTable.empty()) return;
  std::mt19937 rng(7);
  std::normal_distribution<float> g(0, 1);
  noiseTable.resize(65536);
  for (auto& v : noiseTable) v = g(rng);
}

void micNoise(float rms) { noiseRms = rms; }
void micSay(const std::vector<int16_t>& pcm, uint32_t inMs) {
  segs.push_back({(nowMs() + inMs) * (MIC_SAMPLE_RATE / 1000), pcm, false});
}
void micSpeech(uint32_t ms, float rms, uint32_t inMs) {
  // voiced tone with harmonics and a ~4 Hz syllable rhythm, scaled to the wanted loudness
  size_t n = (size_t)ms * MIC_SAMPLE_RATE / 1000;
  std::vector<float> f(n);
  double sumSq = 0;
  for (size_t i = 0; i < n; i++) {
    double t = (double)i / MIC_SAMPLE_RATE;
    double env = 0.65 + 0.35 * sin(2 * M_PI * 4.0 * t);
    double v = sin(2 * M_PI * 170 * t) + 0.5 * sin(2 * M_PI * 340 * t) + 0.3 * sin(2 * M_PI * 680 * t);
    f[i] = (float)(env * v);
    sumSq += f[i] * f[i];
  }
  float scale = n ? rms * 32768.0f / (float)sqrt(sumSq / n) : 0;
  std::vector<int16_t> pcm(n);
  for (size_t i = 0; i < n; i++) pcm[i] = (int16_t)constrain(f[i] * scale, -32767.0f, 32767.0f);
  micSay(pcm, inMs);
}
uint64_t micEndsAtMs() {
  uint64_t end = 0;
  for (auto& s : segs)
    if (!s.echo) end = std::max(end, (s.start + s.pcm.size()) / (MIC_SAMPLE_RATE / 1000));
  return end;
}

static int16_t micSampleAt(uint64_t idx) {
  float v = noiseTable[idx & 0xFFFF] * noiseRms * 32768.0f;
  for (auto& s : segs)
    if (idx >= s.start && idx < s.start + s.pcm.size()) v += s.pcm[idx - s.start];
  return (int16_t)constrain(v, -32768.0f, 32767.0f);
}

// =================================================================== speaker
std::vector<Play> plays;
static uint32_t spkRate = 24000;
static double spkCarryMs = 0;
static bool ampOn = false;

float Play::peak() const {
  int p = 0;
  for (auto v : pcm) p = std::max(p, abs((int)v));
  return p / 32768.0f;
}
float Play::mainHz() const {
  if (pcm.size() < 2 || !rate) return 0;
  size_t cross = 0;
  for (size_t i = 1; i < pcm.size(); i++)
    if ((pcm[i - 1] < 0) != (pcm[i] < 0)) cross++;
  return cross / 2.0f / seconds();
}

bool saveWav(const std::string& path, const std::vector<int16_t>& pcm, uint32_t rate) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return false;
  uint32_t dataBytes = (uint32_t)pcm.size() * 2, v32;
  uint16_t v16;
  fwrite("RIFF", 1, 4, f); v32 = 36 + dataBytes; fwrite(&v32, 4, 1, f);
  fwrite("WAVEfmt ", 1, 8, f); v32 = 16; fwrite(&v32, 4, 1, f);
  v16 = 1; fwrite(&v16, 2, 1, f); fwrite(&v16, 2, 1, f);
  fwrite(&rate, 4, 1, f); v32 = rate * 2; fwrite(&v32, 4, 1, f);
  v16 = 2; fwrite(&v16, 2, 1, f); v16 = 16; fwrite(&v16, 2, 1, f);
  fwrite("data", 1, 4, f); fwrite(&dataBytes, 4, 1, f);
  fwrite(pcm.data(), 2, pcm.size(), f);
  fclose(f);
  return true;
}

bool loadWav(const std::string& path, std::vector<int16_t>& pcm, uint32_t& rate) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  std::string d;
  char buf[65536];
  size_t k;
  while ((k = fread(buf, 1, sizeof(buf), f)) > 0) d.append(buf, k);
  fclose(f);
  if (d.size() < 44 || d.compare(0, 4, "RIFF") || d.compare(8, 4, "WAVE")) return false;
  auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, d.data() + o, 4); return v; };
  auto u16 = [&](size_t o) { uint16_t v; memcpy(&v, d.data() + o, 2); return v; };
  int ch = 1;
  rate = 16000;
  for (size_t p = 12; p + 8 <= d.size();) {
    uint32_t sz = u32(p + 4);
    if (!d.compare(p, 4, "fmt ")) { ch = u16(p + 10); rate = u32(p + 12); }
    if (!d.compare(p, 4, "data")) {
      size_t len = std::min<size_t>(sz ? sz : d.size(), d.size() - (p + 8));
      size_t n = len / (2 * ch);
      pcm.resize(n);
      for (size_t i = 0; i < n; i++) memcpy(&pcm[i], d.data() + p + 8 + i * 2 * ch, 2);
      return true;
    }
    p += 8 + sz + (sz & 1);
  }
  return false;
}

std::vector<int16_t> resampleTo16k(const std::vector<int16_t>& pcm, uint32_t rate) {
  if (rate == 16000 || pcm.empty()) return pcm;
  size_t n = (size_t)((uint64_t)pcm.size() * 16000 / rate);
  std::vector<int16_t> out(n);
  for (size_t i = 0; i < n; i++) {
    double pos = (double)i * rate / 16000.0;
    size_t a = (size_t)pos, b = std::min(a + 1, pcm.size() - 1);
    out[i] = (int16_t)(pcm[a] + (pcm[b] - pcm[a]) * (pos - a));
  }
  return out;
}

// =================================================================== display
uint32_t frames = 0;
int contrast = -1;
std::string outDir = "out";
static uint8_t fb[1024];

void onFrame(const uint8_t* buf, int tileW, int tileH) {
  memcpy(fb, buf, std::min<size_t>(sizeof(fb), (size_t)tileW * 8 * tileH));
  frames++;
}
void onContrast(int c) { contrast = c; }
bool pixel(int x, int y) { return (fb[(y / 8) * 128 + x] >> (y & 7)) & 1; }
int pixelsOn(int x0, int y0, int x1, int y1) {
  int n = 0;
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++) n += pixel(x, y);
  return n;
}
void screenshot(const std::string& name) {
  mkdir(outDir.c_str(), 0755);
  FILE* f = fopen((outDir + "/" + name + ".pbm").c_str(), "wb");
  if (!f) return;
  fprintf(f, "P4\n128 64\n");
  for (int y = 0; y < 64; y++)
    for (int bx = 0; bx < 16; bx++) {
      uint8_t b = 0;
      for (int k = 0; k < 8; k++) b = (b << 1) | (pixel(bx * 8 + k, y) ? 1 : 0);
      fputc(b, f);
    }
  fclose(f);
}

// =================================================================== network state
std::function<HttpResp(const HttpReq&)> httpHandler;
std::vector<HttpReq> httpLog;
bool liveNet = false;
bool mqttBrokerUp = true;
uint64_t mqttAliveUntil = 0;
bool mqttPersistent = false;
std::set<std::string> mqttSubs;
int mqttDropped = 0;
std::vector<MqttMsg> mqttOut, mqttPending;
uint64_t udpPackets = 0, udpBytes = 0;
bool mqttInject(const std::string& topic, const std::string& payload, int qos) {
  bool sessionUp = mqttBrokerUp && nowMs() <= mqttAliveUntil;
  bool queued = mqttPersistent && qos > 0;
  if (!mqttBrokerUp || !mqttSubs.count(topic) || (!sessionUp && !queued)) { mqttDropped++; return false; }
  mqttPending.push_back({nowMs(), topic, payload, false});
  return true;
}
}   // namespace sim

// =================================================================== Arduino core
HardwareSerial Serial;
EspClass ESP;
TwoWire Wire;
WiFiClass WiFi;

// The firmware asks libc for the time; give it the simulated clock.
extern "C" time_t time(time_t* out) {
  time_t t = sim::simTime();
  if (out) *out = t;
  return t;
}

uint32_t millis() { return (uint32_t)sim::nowMs(); }
void delay(uint32_t ms) { sim::advance(ms); }
void pinMode(int, int) {}
int digitalRead(int pin) { return pin == PIN_BUTTON ? (sim::buttonDown ? LOW : HIGH) : HIGH; }
void digitalWrite(int pin, int level) {
  if (pin != PIN_AMP_SD) return;
  bool on = level == HIGH;
  if (on && !sim::ampOn) {
    sim::Play p;
    p.t = sim::nowMs();
    p.rate = sim::spkRate;
    sim::plays.push_back(p);
  }
  sim::ampOn = on;
}
uint32_t analogReadMilliVolts(int pin) {
  if (pin != PIN_BATTERY || sim::battVolts < 0) return 0;
  return (uint32_t)(sim::battVolts * 1000.0f / BAT_DIVIDER);
}
void analogSetPinAttenuation(int, adc_attenuation_t) {}
long random(long howbig) {
  static std::mt19937 rng(1234);
  return howbig > 0 ? (long)(rng() % (unsigned long)howbig) : 0;
}
long map(long x, long in_min, long in_max, long out_min, long out_max) {
  return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}
bool psramFound() { return true; }
void* ps_malloc(size_t n) { return malloc(n); }
void* ps_realloc(void* p, size_t n) { return realloc(p, n); }

bool getLocalTime(struct tm* info, uint32_t) {
  time_t t = time(nullptr);
  localtime_r(&t, info);
  return info->tm_year > (2016 - 1900);
}
void configTzTime(const char* tz, const char*, const char*, const char*) {
  setenv("TZ", tz, 1);
  tzset();
}

size_t HardwareSerial::printf(const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  sim::serialLog += buf;
  if (sim::serialEcho) { fputs(buf, stdout); fflush(stdout); }
  return n;
}
void HardwareSerial::print(const char* s) { printf("%s", s); }
void HardwareSerial::println(const char* s) { printf("%s\n", s); }

// ------------------------------------------------------------------ FreeRTOS
SemaphoreHandle_t xSemaphoreCreateMutex() { static int dummy; return &dummy; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t) { return 1; }   // only one thread runs at a time
BaseType_t xSemaphoreGive(SemaphoreHandle_t) { return 1; }

BaseType_t xTaskCreatePinnedToCore(void (*fn)(void*), const char*, uint32_t, void* arg, int, TaskHandle_t*, int) {
  sim::renderStarted = true;
  sim::renderWake = sim::vnow;
  std::thread([fn, arg] {
    sim::isRenderThread = true;
    {
      std::unique_lock<std::mutex> lk(sim::batonMx);
      sim::batonCv.wait(lk, [] { return sim::turn == 1; });
    }
    fn(arg);
  }).detach();
  return 1;
}
void vTaskDelay(TickType_t ticks) {   // called by the display task: frame done, hand control back
  sim::renderWake = sim::vnow + ticks;
  std::unique_lock<std::mutex> lk(sim::batonMx);
  sim::turn = 0;
  sim::batonCv.notify_all();
  sim::batonCv.wait(lk, [] { return sim::turn == 1; });
}

// ------------------------------------------------------------------ I2S
esp_err_t i2s_driver_install(i2s_port_t, const i2s_config_t*, int, void*) { sim::initNoise(); return ESP_OK; }
esp_err_t i2s_set_pin(i2s_port_t, const i2s_pin_config_t*) { return ESP_OK; }

esp_err_t i2s_read(i2s_port_t, void* dest, size_t bytes, size_t* bytesRead, TickType_t) {
  const uint64_t perMs = MIC_SAMPLE_RATE / 1000;
  size_t n = bytes / 4;
  int32_t* out = (int32_t*)dest;
  uint64_t nowS = sim::nowMs() * perMs;
  // the driver keeps only 8 x 512 samples: audio older than that was overwritten
  if (sim::micCursor + 4096 < nowS) sim::micCursor = nowS - 4096;
  for (size_t i = 0; i < n; i++) out[i] = (int32_t)sim::micSampleAt(sim::micCursor + i) * (1 << MIC_SHIFT);
  sim::micCursor += n;
  if (sim::micCursor > nowS) sim::advance((uint32_t)((sim::micCursor - nowS + perMs - 1) / perMs));   // wait for the samples
  if (bytesRead) *bytesRead = n * 4;
  // forget speech that is fully in the past
  for (size_t i = 0; i < sim::segs.size();)
    if (sim::segs[i].start + sim::segs[i].pcm.size() + 8192 < sim::micCursor) sim::segs.erase(sim::segs.begin() + i);
    else i++;
  return ESP_OK;
}

esp_err_t i2s_zero_dma_buffer(i2s_port_t port) {
  if (port == I2S_NUM_0) sim::micCursor = sim::nowMs() * (MIC_SAMPLE_RATE / 1000);
  return ESP_OK;
}
esp_err_t i2s_set_clk(i2s_port_t, uint32_t rate, uint32_t, i2s_channel_t) { sim::spkRate = rate; return ESP_OK; }

esp_err_t i2s_write(i2s_port_t, const void* src, size_t bytes, size_t* bytesWritten, TickType_t) {
  size_t fr = bytes / 4;
  const int16_t* s = (const int16_t*)src;
  if (sim::ampOn && !sim::plays.empty()) {
    sim::Play& p = sim::plays.back();
    p.rate = sim::spkRate;
    for (size_t i = 0; i < fr; i++) p.pcm.push_back(s[i * 2]);
    if (sim::echoGain > 0) {   // the microphone sits next to the speaker and hears it
      uint64_t nowS = sim::nowMs() * (MIC_SAMPLE_RATE / 1000);
      if (sim::echoCursor < nowS) sim::echoCursor = nowS;
      size_t m = fr * MIC_SAMPLE_RATE / sim::spkRate;
      bool joined = !sim::segs.empty() && sim::segs.back().echo &&
                    sim::segs.back().start + sim::segs.back().pcm.size() == sim::echoCursor;
      if (!joined) sim::segs.push_back({sim::echoCursor, {}, true});
      auto& e = sim::segs.back().pcm;
      for (size_t j = 0; j < m; j++) e.push_back((int16_t)(s[(j * sim::spkRate / MIC_SAMPLE_RATE) * 2] * sim::echoGain));
      sim::echoCursor += m;
    }
  }
  sim::spkCarryMs += fr * 1000.0 / sim::spkRate;   // writing blocks for as long as the audio lasts
  uint32_t ms = (uint32_t)sim::spkCarryMs;
  sim::spkCarryMs -= ms;
  sim::advance(ms);
  if (bytesWritten) *bytesWritten = bytes;
  return ESP_OK;
}

// ------------------------------------------------------------------ U8g2 hardware callbacks (no display attached)
extern "C" uint8_t sim_u8x8_byte(u8x8_t*, uint8_t, uint8_t, void*) { return 1; }
extern "C" uint8_t sim_u8x8_gpio(u8x8_t*, uint8_t, uint8_t, void*) { return 1; }

// ------------------------------------------------------------------ Wi-Fi, TCP, UDP
wl_status_t WiFiClass::status() { return sim::wifiUp ? WL_CONNECTED : WL_DISCONNECTED; }
bool WiFiClass::setSleep(bool on) { sim::wifiSleep = on; return true; }
void WiFiClass::begin(const char*, const char*) {}

int WiFiClient::connect(IPAddress ip, uint16_t port) { return connect(ip.toString().c_str(), port); }
int WiFiClient::connect(const char* host, uint16_t port) {
  stop();
  struct addrinfo hints = {}, *res = nullptr;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, std::to_string(port).c_str(), &hints, &res) || !res) return 0;
  fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  int ok = fd >= 0 && ::connect(fd, res->ai_addr, res->ai_addrlen) == 0;
  freeaddrinfo(res);
  if (!ok) { stop(); return 0; }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
  return 1;
}
size_t WiFiClient::write(const uint8_t* buf, size_t n) {
  if (fd < 0) return 0;
  ssize_t k = ::send(fd, buf, n, 0);
  if (k < 0) { stop(); return 0; }
  return (size_t)k;
}
int WiFiClient::available() {
  if (fd < 0) return 0;
  int n = 0;
  if (ioctl(fd, FIONREAD, &n) < 0) return 0;
  if (n == 0) {   // 0 bytes and readable means the peer closed the connection
    struct pollfd p = {fd, POLLIN, 0};
    char c;
    if (poll(&p, 1, 0) > 0 && (p.revents & (POLLIN | POLLHUP)) && ::recv(fd, &c, 1, MSG_PEEK) == 0) stop();
  }
  return n;
}
int WiFiClient::read() {
  uint8_t c;
  return read(&c, 1) == 1 ? c : -1;
}
int WiFiClient::read(uint8_t* buf, size_t n) {
  if (fd < 0 || available() <= 0) return -1;
  ssize_t k = ::recv(fd, buf, n, 0);
  if (k <= 0) { stop(); return -1; }
  return (int)k;
}
void WiFiClient::stop() {
  if (fd >= 0) ::close(fd);
  fd = -1;
}
uint8_t WiFiClient::connected() {
  if (fd < 0) return 0;
  available();   // notices a closed peer
  return fd >= 0;
}

int WiFiUDP::beginPacket(IPAddress ip, uint16_t p) { return beginPacket(ip.toString().c_str(), p); }
int WiFiUDP::beginPacket(const char* h, uint16_t p) {
  host = h;
  port = p;
  pkt.clear();
  return 1;
}
size_t WiFiUDP::write(const uint8_t* buf, size_t n) {
  pkt.append((const char*)buf, n);
  return n;
}
int WiFiUDP::endPacket() {
  sim::udpPackets++;
  sim::udpBytes += pkt.size();
  if (!sim::liveNet) return 1;
  if (fd < 0) fd = socket(AF_INET, SOCK_DGRAM, 0);
  struct sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  inet_pton(AF_INET, host.c_str(), &a.sin_addr);
  return sendto(fd, pkt.data(), pkt.size(), 0, (struct sockaddr*)&a, sizeof(a)) >= 0;
}

// ------------------------------------------------------------------ HTTP
static std::string lower(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}

bool HTTPClient::begin(WiFiClient&, const String& u) {
  url = u.s;
  reqHeaders.clear();
  respHeaders.clear();
  body.data.clear();
  body.pos = 0;
  return true;
}
void HTTPClient::collectHeaders(const char* keys[], size_t n) {
  wanted.clear();
  for (size_t i = 0; i < n; i++) wanted.push_back(lower(keys[i]));
}
void HTTPClient::addHeader(const String& name, const String& value) { reqHeaders[name.s] = value.s; }

static size_t curlBody(char* p, size_t sz, size_t n, void* user) {
  ((std::string*)user)->append(p, sz * n);
  return sz * n;
}
static size_t curlHeader(char* p, size_t sz, size_t n, void* user) {
  std::string line(p, sz * n);
  size_t colon = line.find(':');
  if (colon != std::string::npos) {
    std::string v = line.substr(colon + 1);
    while (!v.empty() && (v.back() == '\r' || v.back() == '\n' || v.back() == ' ')) v.pop_back();
    while (!v.empty() && v.front() == ' ') v.erase(0, 1);
    (*(std::map<std::string, std::string>*)user)[lower(line.substr(0, colon))] = v;
  }
  return sz * n;
}

int HTTPClient::sendRequest(const char* method, uint8_t* payload, size_t size) {
  sim::HttpReq req;
  req.method = method;
  req.url = url;
  req.headers = reqHeaders;
  if (payload) req.body.assign((const char*)payload, size);
  sim::httpLog.push_back(req);
  if (WiFi.status() != WL_CONNECTED) return -1;

  if (sim::httpHandler) {
    sim::HttpResp r = sim::httpHandler(req);
    if (r.status <= 0) return r.status;
    if (r.delayMs > (uint32_t)timeoutMs) { sim::advance(timeoutMs); return -11; }
    sim::advance(r.delayMs);
    for (auto& h : r.headers) respHeaders[lower(h.first)] = h.second;
    if (!r.chunked) respHeaders["content-length"] = std::to_string(r.body.size());
    body.data = r.body;
    return r.status;
  }
  if (!sim::liveNet) return -1;

  CURL* c = curl_easy_init();
  struct curl_slist* hl = curl_slist_append(nullptr, "Expect:");
  for (auto& h : reqHeaders) hl = curl_slist_append(hl, (h.first + ": " + h.second).c_str());
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_HTTPHEADER, hl);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, (long)connectTimeoutMs);
  curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, (long)timeoutMs);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curlBody);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &body.data);
  curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, curlHeader);
  curl_easy_setopt(c, CURLOPT_HEADERDATA, &respHeaders);
  if (payload) {
    curl_easy_setopt(c, CURLOPT_POST, 1L);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, (const char*)payload);
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)size);
  }
  curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
  CURLcode rc = curl_easy_perform(c);
  long status = 0;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
  curl_slist_free_all(hl);
  curl_easy_cleanup(c);
  sim::nowMs();   // catch the clock up after the blocking call
  if (rc == CURLE_OPERATION_TIMEDOUT) return -11;
  if (rc != CURLE_OK) return -1;
  return (int)status;
}

String HTTPClient::header(const char* name) {
  std::string k = lower(name);
  if (std::find(wanted.begin(), wanted.end(), k) == wanted.end()) return String();
  auto it = respHeaders.find(k);
  return it == respHeaders.end() ? String() : String(it->second);
}
int HTTPClient::getSize() {
  auto it = respHeaders.find("content-length");
  return it == respHeaders.end() ? -1 : atoi(it->second.c_str());
}
String HTTPClient::getString() {
  String s(body.data.substr(body.pos));
  body.pos = body.data.size();
  return s;
}
int HTTPClient::writeToStream(Stream* out) {
  size_t n = body.data.size() - body.pos;
  size_t k = out->write((const uint8_t*)body.data.data() + body.pos, n);
  body.pos = body.data.size();
  return k == n ? (int)n : -10;   // HTTPC_ERROR_STREAM_WRITE
}
Stream& HTTPClient::getStream() { return body; }
String HTTPClient::errorToString(int code) {
  switch (code) {
    case -1: return String("connection refused");
    case -10: return String("Stream write error");
    case -11: return String("read Timeout");
    default: return String("HTTP error");
  }
}
