#pragma once
// Simulator stand-in for the ESP32 HTTPClient. Offline tests answer requests
// from sim::httpHandler; the live build sends them with libcurl.
#include <Arduino.h>
#include <WiFi.h>
#include <map>
#include <vector>

class HTTPClient {
 public:
  bool begin(WiFiClient& client, const String& url);
  void setConnectTimeout(int ms) { connectTimeoutMs = ms; }
  void setTimeout(int ms) { timeoutMs = ms; }
  void collectHeaders(const char* keys[], size_t n);
  void addHeader(const String& name, const String& value);
  int sendRequest(const char* method, uint8_t* payload, size_t size);
  int GET() { return sendRequest("GET", nullptr, 0); }
  String header(const char* name);     // only headers named in collectHeaders(), like the real one
  int getSize();                       // Content-Length, or -1 when the body is chunked
  String getString();
  int writeToStream(Stream* out);
  Stream& getStream();
  String errorToString(int code);
  void end() {}

 private:
  class BodyStream : public Stream {
   public:
    std::string data;
    size_t pos = 0;
    size_t write(uint8_t) override { return 0; }
    int available() override { return (int)(data.size() - pos); }
    int read() override { return pos < data.size() ? (uint8_t)data[pos++] : -1; }
    int peek() override { return pos < data.size() ? (uint8_t)data[pos] : -1; }
  };
  std::string url;
  int connectTimeoutMs = 5000, timeoutMs = 5000;
  std::vector<std::string> wanted;
  std::map<std::string, std::string> reqHeaders, respHeaders;   // response keys are lower case
  BodyStream body;
};
