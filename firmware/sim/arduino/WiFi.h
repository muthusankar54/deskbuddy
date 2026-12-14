#pragma once
// Simulator stand-in for WiFi.h, WiFiClientSecure.h and WiFiUdp.h.
#include <Arduino.h>

enum wl_status_t { WL_IDLE_STATUS = 0, WL_CONNECTED = 3, WL_DISCONNECTED = 6 };
enum wifi_mode_t { WIFI_OFF = 0, WIFI_STA = 1 };

class WiFiClass {
 public:
  wl_status_t status();
  void mode(wifi_mode_t) {}
  bool setSleep(bool on);
  void begin(const char* ssid, const char* pass);
  IPAddress localIP() { return IPAddress(192, 168, 1, 77); }
  int RSSI() { return -52; }
};
extern WiFiClass WiFi;

// Plain TCP socket. Only the live build really connects (real PubSubClient uses it).
class WiFiClient : public Client {
 public:
  ~WiFiClient() override { stop(); }
  int connect(IPAddress ip, uint16_t port) override;
  int connect(const char* host, uint16_t port) override;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* buf, size_t n) override;
  int available() override;
  int read() override;
  int read(uint8_t* buf, size_t n) override;
  int peek() override { return -1; }
  void flush() override {}
  void stop() override;
  uint8_t connected() override;
  operator bool() override { return fd >= 0; }

 private:
  int fd = -1;
};

class WiFiClientSecure : public WiFiClient {
 public:
  void setInsecure() {}
};

class WiFiUDP {
 public:
  int beginPacket(IPAddress ip, uint16_t port);
  int beginPacket(const char* host, uint16_t port);
  size_t write(const uint8_t* buf, size_t n);
  int endPacket();

 private:
  int fd = -1;
  std::string host;
  uint16_t port = 0;
  std::string pkt;
};
