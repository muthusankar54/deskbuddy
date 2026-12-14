#!/bin/bash
# Builds the DeskBuddy desktop simulator tests (macOS / Linux, needs a C++17 compiler and libcurl).
#   ./build.sh            -> build/test_offline  (and build/test_live)
# The firmware sources in ../src are compiled unchanged against the stand-in
# headers in ./arduino and the real U8g2 + ArduinoJson (+ PubSubClient for the
# live build) that PlatformIO downloaded, so run `pio run` in firmware/ once first.
set -euo pipefail
cd "$(dirname "$0")"

LIBS=../.pio/libdeps/deskbuddy
if [ ! -d "$LIBS/U8g2/src/clib" ]; then
  echo "Libraries not found in $LIBS. Run 'pio run' in firmware/ once first." >&2
  exit 1
fi

B=build
mkdir -p $B/gen $B/u8g2 $B/offline $B/live
for h in Client IPAddress Stream Print Wire; do echo '#include <Arduino.h>' > $B/gen/$h.h; done
for h in WiFiClient WiFiClientSecure WiFiUdp; do echo '#include <WiFi.h>' > $B/gen/$h.h; done

CXX="${CXX:-c++}"
CC="${CC:-cc}"
JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
FLAGS="-std=c++17 -O1 -g -Wall -Wno-unused-function -DDESKBUDDY_SIM \
  -DARDUINOJSON_ENABLE_ARDUINO_STRING=1 -DARDUINOJSON_ENABLE_ARDUINO_STREAM=1 -DARDUINOJSON_ENABLE_ARDUINO_PRINT=0 \
  -I arduino -I $B/gen -I . -I ../include -I ../src -I $LIBS/U8g2/src/clib -I $LIBS/ArduinoJson/src"
# The live test can use the real device key so it matches the n8n credential.
[ -n "${SIM_DEVICE_KEY:-}" ] && FLAGS="$FLAGS -DDESKBUDDY_KEY=\"$SIM_DEVICE_KEY\""
[ -n "${SIM_N8N_BASE:-}" ] && FLAGS="$FLAGS -DN8N_BASE=\"$SIM_N8N_BASE\""

# A changed flag (for example another device key) must rebuild everything: file dates alone would miss it.
if [ "$(cat $B/flags.txt 2>/dev/null)" != "$FLAGS" ]; then
  rm -f $B/offline/*.o $B/live/*.o
  printf '%s' "$FLAGS" > $B/flags.txt
fi

# 1. the real U8g2 C library (slow because of the font file; built once)
if [ ! -f $B/libu8g2.a ]; then
  echo "building U8g2 (first time only)..."
  ls $LIBS/U8g2/src/clib/*.c | xargs -P "$JOBS" -I{} sh -c "$CC -O1 -w -c {} -o $B/u8g2/\$(basename {} .c).o"
  ar rcs $B/libu8g2.a $B/u8g2/*.o
fi

compile() {   # compile <outdir> <extra flags> <sources...>
  local out=$1 extra=$2; shift 2
  for src in "$@"; do
    local obj="$out/$(basename "${src%.*}").o"
    if [ ! -f "$obj" ] || [ -n "$(find "$src" ../src ../include . -maxdepth 2 \( -name '*.h' -o -name "$(basename "$src")" \) -newer "$obj" 2>/dev/null | head -1)" ]; then
      echo "  $src"
      $CXX $FLAGS $extra -c "$src" -o "$obj" &
    fi
  done
  wait
}

FW="../src/main.cpp ../src/audio.cpp ../src/face.cpp ../src/net.cpp"

echo "offline build (fake broker and server, virtual clock)"
compile $B/offline "-I fake_mqtt" $FW sim.cpp test_offline.cpp
$CXX -o $B/test_offline $B/offline/*.o $B/libu8g2.a -lcurl

echo "live build (real MQTT, HTTP and UDP to the server stack)"
compile $B/live "-I $LIBS/PubSubClient/src" $FW sim.cpp test_live.cpp $LIBS/PubSubClient/src/PubSubClient.cpp
$CXX -o $B/test_live $B/live/*.o $B/libu8g2.a -lcurl

echo "built: $B/test_offline  $B/test_live"
