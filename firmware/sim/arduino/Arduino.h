#pragma once
// Host stand-in for the Arduino-ESP32 core. Used only by the desktop simulator
// in firmware/sim, so the real firmware sources can run on a PC without a board.
#include <ctype.h>
#include <strings.h>
#include <time.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using std::isnan;
using std::max;
using std::min;

typedef uint8_t byte;
typedef bool boolean;

#define PI 3.1415926535897932384626433832795
#define HIGH 1
#define LOW 0
#define INPUT 0x01
#define OUTPUT 0x03
#define INPUT_PULLUP 0x05
#define PROGMEM
#define PGM_P const char*
#define pgm_read_byte_near(a) (*(const uint8_t*)(a))
#define constrain(amt, low, high) ((amt) < (low) ? (low) : ((amt) > (high) ? (high) : (amt)))
typedef enum { ADC_0db, ADC_2_5db, ADC_6db, ADC_11db } adc_attenuation_t;

uint32_t millis();
void delay(uint32_t ms);
inline void yield() {}
void pinMode(int pin, int mode);
int digitalRead(int pin);
void digitalWrite(int pin, int level);
uint32_t analogReadMilliVolts(int pin);
void analogSetPinAttenuation(int pin, adc_attenuation_t a);
long random(long howbig);
long map(long x, long in_min, long in_max, long out_min, long out_max);
bool psramFound();
void* ps_malloc(size_t n);
void* ps_realloc(void* p, size_t n);
bool getLocalTime(struct tm* info, uint32_t ms = 5000);
void configTzTime(const char* tz, const char* s1, const char* s2 = nullptr, const char* s3 = nullptr);

// ------------------------------------------------------------------ String
class String {
 public:
  std::string s;
  String() {}
  String(const char* c) : s(c ? c : "") {}
  String(const std::string& x) : s(x) {}
  explicit String(int v) : s(std::to_string(v)) {}
  String& operator=(const char* c) { s = c ? c : ""; return *this; }
  size_t length() const { return s.size(); }
  const char* c_str() const { return s.c_str(); }
  bool isEmpty() const { return s.empty(); }
  bool reserve(size_t n) { s.reserve(n); return true; }
  bool concat(const char* c) { if (c) s += c; return true; }
  String& operator+=(char c) { s += c; return *this; }
  String& operator+=(const char* c) { if (c) s += c; return *this; }
  String& operator+=(const String& o) { s += o.s; return *this; }
  char operator[](size_t i) const { return i < s.size() ? s[i] : 0; }
  String substring(size_t a, size_t b) const { return a >= s.size() ? String() : String(s.substr(a, b - a)); }
  bool startsWith(const char* p) const { return s.compare(0, strlen(p), p) == 0; }
  bool equalsIgnoreCase(const char* o) const { return strcasecmp(s.c_str(), o) == 0; }
  bool operator==(const char* o) const { return s == (o ? o : ""); }
  bool operator==(const String& o) const { return s == o.s; }
};
inline String operator+(const String& a, const String& b) { return String(a.s + b.s); }
inline String operator+(const String& a, const char* b) { return String(a.s + (b ? b : "")); }
inline String operator+(const char* a, const String& b) { return String(std::string(a ? a : "") + b.s); }

// ------------------------------------------------------------------ Print / Stream / Client
class Print {
 public:
  virtual ~Print() {}
  virtual size_t write(uint8_t c) = 0;
  virtual size_t write(const uint8_t* buf, size_t n) {
    size_t k = 0;
    while (k < n && write(buf[k])) k++;
    return k;
  }
  virtual void flush() {}
};

class Printable {
 public:
  virtual ~Printable() {}
  virtual size_t printTo(Print& p) const = 0;
};

class Stream : public Print {
 public:
  virtual int available() = 0;
  virtual int read() = 0;
  virtual int peek() = 0;
  size_t readBytes(char* buf, size_t n) {
    size_t k = 0;
    while (k < n) {
      int c = read();
      if (c < 0) break;
      buf[k++] = (char)c;
    }
    return k;
  }
  size_t readBytes(uint8_t* buf, size_t n) { return readBytes((char*)buf, n); }
};

class IPAddress {
 public:
  uint8_t b[4] = {0, 0, 0, 0};
  IPAddress() {}
  IPAddress(uint8_t a, uint8_t b1, uint8_t c, uint8_t d) { b[0] = a; b[1] = b1; b[2] = c; b[3] = d; }
  bool fromString(const char* str) {
    int a, b1, c, d;
    char tail;
    if (sscanf(str, "%d.%d.%d.%d%c", &a, &b1, &c, &d, &tail) != 4) return false;
    if ((a | b1 | c | d) & ~255) return false;
    b[0] = a; b[1] = b1; b[2] = c; b[3] = d;
    return true;
  }
  String toString() const {
    char buf[20];
    snprintf(buf, sizeof(buf), "%d.%d.%d.%d", b[0], b[1], b[2], b[3]);
    return String(buf);
  }
  uint8_t operator[](int i) const { return b[i]; }
};

class Client : public Stream {
 public:
  virtual int connect(IPAddress ip, uint16_t port) = 0;
  virtual int connect(const char* host, uint16_t port) = 0;
  virtual int read(uint8_t* buf, size_t size) = 0;
  using Stream::read;
  virtual void stop() = 0;
  virtual uint8_t connected() = 0;
  virtual operator bool() = 0;
};

class TwoWire {
 public:
  bool begin(int sda = -1, int scl = -1) { (void)sda; (void)scl; return true; }
};
extern TwoWire Wire;

// ------------------------------------------------------------------ Serial / ESP
class HardwareSerial {
 public:
  void begin(unsigned long) {}
  size_t printf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  void println(const char* s = "");
  void print(const char* s);
};
extern HardwareSerial Serial;

class EspClass {
 public:
  uint32_t getFreeHeap() { return 250000; }
};
extern EspClass ESP;

// ------------------------------------------------------------------ FreeRTOS bits
typedef struct { int unused; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {0}
#define portENTER_CRITICAL(m) ((void)(m))
#define portEXIT_CRITICAL(m) ((void)(m))
typedef void* SemaphoreHandle_t;
typedef void* TaskHandle_t;
typedef uint32_t TickType_t;
typedef int BaseType_t;
#define portMAX_DELAY 0xFFFFFFFFu
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
SemaphoreHandle_t xSemaphoreCreateMutex();
BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t wait);
BaseType_t xSemaphoreGive(SemaphoreHandle_t m);
BaseType_t xTaskCreatePinnedToCore(void (*fn)(void*), const char* name, uint32_t stack, void* arg, int prio,
                                   TaskHandle_t* handle, int core);
void vTaskDelay(TickType_t ticks);
