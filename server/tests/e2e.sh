#!/bin/bash
# End-to-end test of the running DeskBuddy stack, with the real firmware code
# standing in for the device (firmware/sim/build/test_live).
#
#   server/tests/e2e.sh            the docker compose stack (run from anywhere)
#   server/tests/e2e.sh native     the no-Docker stack started by native-stack.sh
#
# What it does:
#   1. checks n8n is up and that the device key is enforced
#   2. makes test recordings with the stack's own text-to-speech
#   3. runs the firmware simulator: wake word -> question -> spoken answer, sets a
#      reminder by voice, waits for n8n to push it, acknowledges it, logs water,
#      asks about water and weather, and receives a morning brief
#   4. checks what ended up in Postgres
# It needs firmware/sim built (./firmware/sim/build.sh) and python3.
# It adds one reminder ("check the oven") and one water entry to the database.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-docker}"
OUT="$ROOT/firmware/sim/out-live"
mkdir -p "$OUT"
cd "$ROOT/server"

if [ "$MODE" = native ]; then
  T="$ROOT/.tools"
  ENV_FILE="$T/run/native.env"
  dbq() { "$T/venv/lib/python3.11/site-packages/pgserver/pginstall/bin/psql" -h 127.0.0.1 -p 5433 -U n8n -d deskbuddy -At -c "$1"; }
  n8n_cli() { ( . "$T/run/n8n.env"; "$T/n8n/node_modules/.bin/n8n" "$@" ); }
  IMPORT_DIR="$OUT"
else
  ENV_FILE=.env
  dbq() { docker compose exec -T postgres psql -U n8n -d deskbuddy -At -c "$1"; }
  n8n_cli() { docker compose exec -T n8n n8n "$@"; }
  IMPORT_DIR=/tmp
fi
set -a; . "$ENV_FILE"; set +a
: "${DESKBUDDY_KEY:?DESKBUDDY_KEY missing in $ENV_FILE}"
N8N=http://127.0.0.1:5678
TTS=http://127.0.0.1:8000/v1/audio/speech
TTS_MODEL="${TTS_MODEL:-speaches-ai/Kokoro-82M-v1.0-ONNX}"
TTS_VOICE="${TTS_VOICE:-af_heart}"

pass=0; fail=0
ok()  { pass=$((pass + 1)); echo "  ok    $1"; }
bad() { fail=$((fail + 1)); echo "  FAIL  $1"; }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

echo "1. server checks"
check "n8n is up" '[ "$(curl -s -o /dev/null -w "%{http_code}" $N8N/healthz)" = 200 ]'
check "no device key -> 403" '[ "$(curl -s -o /dev/null -w "%{http_code}" "$N8N/webhook/deskbuddy/say?text=hi")" = 403 ]'
check "wrong device key -> 403" '[ "$(curl -s -o /dev/null -w "%{http_code}" -H "X-DeskBuddy-Key: wrong" "$N8N/webhook/deskbuddy/say?text=hi")" = 403 ]'
curl -s -o "$OUT/say.wav" -D "$OUT/say.headers" -H "X-DeskBuddy-Key: $DESKBUDDY_KEY" "$N8N/webhook/deskbuddy/say?text=Hello%20from%20the%20test"
check "say returns a WAV" 'head -c 4 "$OUT/say.wav" | grep -q RIFF && grep -qi "^content-type: audio/wav" "$OUT/say.headers"'

echo "2. test recordings (made with the stack's text-to-speech)"
speak() {   # speak <name> <text>
  curl -s -o "$OUT/$1.wav" -H 'Content-Type: application/json' "$TTS" \
    -d "$(python3 -c 'import json,sys; print(json.dumps({"model": sys.argv[1], "voice": sys.argv[2], "input": sys.argv[3], "response_format": "wav"}))' "$TTS_MODEL" "$TTS_VOICE" "$2")"
  head -c 4 "$OUT/$1.wav" | grep -q RIFF
}
speak wake "Hey Jarvis" && speak q_time "What time is it?" && speak q_remind "Remind me to check the oven in one minute" &&
  speak q_drank "I just drank a glass of water" && speak q_water "How much water did I drink today?" &&
  speak q_weather "Will it rain tomorrow?" && speak q_list "What reminders do I have?"
check "text-to-speech made the recordings" '[ $? = 0 ]'
# wake word, a one second pause, then the question: what a person does
python3 - "$OUT" <<'EOF'
import sys, wave
d = sys.argv[1]
a, b = wave.open(f"{d}/wake.wav"), wave.open(f"{d}/q_time.wav")
out = wave.open(f"{d}/wake_then_time.wav", "wb")
out.setparams(a.getparams())
out.writeframes(a.readframes(a.getnframes()) + b"\0" * (a.getframerate() * a.getsampwidth()) + b.readframes(b.getnframes()))
out.close()
EOF

echo "3. a copy of the morning-brief chain that can be triggered on demand"
python3 - "$ROOT/server/workflows/3-deskbuddy-reminders.json" "$OUT/test-brief.json" "${HOSTS_LOCAL:-0}" <<'EOF'
import json, sys
wf = json.load(open(sys.argv[1]))
keep = ["Brief config", "Today reminders", "Brief weather", "Compose brief", "Send brief"]
nodes = [n for n in wf["nodes"] if n["name"] in keep]
nodes.insert(0, {"parameters": {"path": "deskbuddy-test/brief", "options": {}}, "id": "e2e-brief-trigger", "name": "Test trigger",
                 "type": "n8n-nodes-base.webhook", "typeVersion": 2, "position": [0, 0], "webhookId": "e2e-brief-trigger"})
conn = {k: v for k, v in wf["connections"].items() if k in keep}
conn["Test trigger"] = {"main": [[{"node": "Brief config", "type": "main", "index": 0}]]}
json.dump({"id": "deskbuddy-test-brief", "name": "DeskBuddy - TEST brief (safe to delete)", "nodes": nodes, "connections": conn,
           "active": False, "settings": wf["settings"], "pinData": {}}, open(sys.argv[2], "w"))
EOF
[ "$MODE" = native ] || docker compose cp "$OUT/test-brief.json" n8n:/tmp/test-brief.json > /dev/null
n8n_cli import:workflow --input="$IMPORT_DIR/test-brief.json" > /dev/null 2>&1 && n8n_cli publish:workflow --id=deskbuddy-test-brief > /dev/null 2>&1
check "test brief workflow published" '[ $? = 0 ]'
sleep 8   # n8n picks up a published workflow within a few seconds

echo "4. the device (real firmware code, simulated board) against the stack"
start_id="$(dbq 'select coalesce(max(id),0) from events')"
start_rem="$(dbq 'select coalesce(max(id),0) from reminders')"
(cd "$ROOT/firmware/sim" && SIM_DEVICE_KEY="$DESKBUDDY_KEY" ./build.sh > "$OUT/build.log" 2>&1) || { cat "$OUT/build.log"; bad "simulator build"; }
# The firmware does not listen for the wake word at night (SLEEP_HOUR 23 to WAKE_HOUR 7 in config.h).
hour=$((10#$(date +%H)))
if [ -z "${SIM_CLOCK:-}" ] && { [ "$hour" -ge 23 ] || [ "$hour" -lt 7 ]; }; then
  export SIM_CLOCK=12:00
  echo "    (it is night: the simulated device's clock is set to 12:00 so the wake word is on)"
fi
SIM_OUT="$OUT" "$ROOT/firmware/sim/build/test_live" \
  "say:$OUT/wake_then_time.wav" \
  "ptt:$OUT/q_remind.wav" \
  "alert:150" tap \
  "ptt:$OUT/q_drank.wav" \
  "ptt:$OUT/q_water.wav" \
  "ptt:$OUT/q_weather.wav" \
  "sh:curl -s -o /dev/null $N8N/webhook/deskbuddy-test/brief" \
  "alert:30" "shot:live-brief" tap \
  "ptt:$OUT/q_list.wav" > "$OUT/device.log" 2>&1
grep -E "^RESULT|^\[voice\] reply|^\[alert\]|^\[error\]" "$OUT/device.log" | sed 's/^/    /'
res() { grep "^RESULT" "$OUT/device.log" | sed -n "$1p"; }
check "device boots and reaches MQTT"                     'res 1 | grep -q "boot ok=1"'
check "wake word -> question -> spoken answer"            'res 2 | grep -q "say ok=1" && res 2 | grep -qi "reply=\"It.s [0-9]"'
check "reminder set by voice (push-to-talk)"              'res 3 | grep -q "ptt ok=1" && res 3 | grep -qi "check the oven in 1 minute"'
check "n8n pushed the reminder to the device, spoken"     'res 4 | grep -q "alert ok=1" && res 4 | grep -qi "Reminder: Check the oven" && ! res 4 | grep -q "spoken_s=0.0"'
check "tap dismisses the reminder"                        'res 5 | grep -q "tap ok=1"'
check "water logged by voice"                             'res 6 | grep -q "ptt ok=1" && res 6 | grep -qi "glass"'
check "water count answered"                              'res 7 | grep -q "ptt ok=1" && res 7 | grep -qiE "logged [0-9]+ glass"'
check "weather question answered by the LLM"              'res 8 | grep -q "ptt ok=1"'
check "morning brief arrives on the device"               'res 10 | grep -q "alert ok=1" && res 10 | grep -qi "Morning brief: Good morning"'
check "reminder list answered"                            'res 13 | grep -q "ptt ok=1" && res 13 | grep -qi "reminder"'

echo "5. what the database holds now"
check "reminder stored, then marked done after it fired"  '[ "$(dbq "select count(*) from reminders where id > $start_rem and text ilike '"'"'check the oven'"'"' and done")" = 1 ]'
check "tap acknowledgement logged (device -> MQTT -> n8n)" '[ "$(dbq "select count(*) from events where id > $start_id and type = '"'"'reminder_ack'"'"' and payload->>'"'"'text'"'"' ilike '"'"'check the oven'"'"'")" = 1 ]'
check "water glass logged"                                '[ "$(dbq "select count(*) from events where id > $start_id and type = '"'"'water_ack'"'"'")" -ge 1 ]'
check "conversation kept for context"                     '[ "$(dbq "select count(*) from conversation")" -ge 8 ]'

n8n_cli unpublish:workflow --id=deskbuddy-test-brief > /dev/null 2>&1
echo
echo "$pass passed, $fail failed   (device log: $OUT/device.log, spoken replies: $OUT/reply-*.wav)"
[ "$fail" = 0 ]
