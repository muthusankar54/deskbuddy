#pragma once
// ---------------------------------------------------------------
// Template. Copy it to secrets.h (git-ignored) and fill it in:
//   cp firmware/include/secrets.example.h firmware/include/secrets.h
// Never commit secrets.h.
// ---------------------------------------------------------------

// Wi-Fi (2.4 GHz only - ESP32 cannot join 5 GHz networks)
#define WIFI_SSID      "your-wifi-name"
#define WIFI_PASS      "your-wifi-password"

// The PC / mini-server running docker compose (use its LAN IP, not localhost)
#define N8N_BASE       "http://192.168.1.50:5678"

// Must match DESKBUDDY_KEY in server/.env (the "DeskBuddy device key" credential in n8n,
// header name: X-DeskBuddy-Key)
#define DESKBUDDY_KEY  "change-me-long-random-string"

// Mosquitto broker from docker compose (same machine as n8n)
#define MQTT_HOST      "192.168.1.50"
#define MQTT_PORT      1883
#define MQTT_USER      ""      // leave empty if broker allows anonymous
#define MQTT_PASS      ""

// Wake-word container host. Defaults to MQTT_HOST (same machine); uncomment only if it runs elsewhere.
// #define WAKE_HOST   "192.168.1.50"

// Your desk location for the idle weather line (example: Mumbai city centre)
#define LATITUDE       "19.0760"
#define LONGITUDE      "72.8777"
