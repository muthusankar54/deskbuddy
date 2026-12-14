#pragma once
// Secrets for the desktop simulator only (config.h includes this instead of
// secrets.h when DESKBUDDY_SIM is defined). Nothing here is a real credential:
// the simulator talks to the test stack on this computer.
#define WIFI_SSID      "sim-wifi"
#define WIFI_PASS      "sim-pass"
#ifndef N8N_BASE
#define N8N_BASE       "http://127.0.0.1:5678"
#endif
#ifndef DESKBUDDY_KEY
#define DESKBUDDY_KEY  "sim-device-key"
#endif
#define MQTT_HOST      "127.0.0.1"
#define MQTT_PORT      1883
#define MQTT_USER      ""
#define MQTT_PASS      ""
#define LATITUDE       "19.0760"
#define LONGITUDE      "72.8777"
