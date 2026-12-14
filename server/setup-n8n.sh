#!/bin/bash
# One-time n8n setup: creates the four credentials, imports the three DeskBuddy
# workflows already linked to them, and publishes (activates) them.
# Run it after `docker compose up -d`, instead of the manual steps in the README:
#
#   ./setup-n8n.sh
#
# It reads server/.env (POSTGRES_PASSWORD, DESKBUDDY_KEY, optional LLM_API_KEY, LLM_URL, LLM_MODEL).
# DESKBUDDY_KEY must be the same string as in firmware/include/secrets.h.
# Running it again updates the credentials and workflows in place.
#
# Advanced: ENV_FILE picks another env file, N8N_CMD is the path of an n8n
# program to use (default: the one inside the compose container) and HOSTS_LOCAL=1 points
# everything at 127.0.0.1; tests/native-stack.sh uses them to test without Docker.
set -euo pipefail
cd "$(dirname "$0")"

ENV_FILE="${ENV_FILE:-.env}"
[ -f "$ENV_FILE" ] || { echo "$ENV_FILE not found. Copy .env.example to .env and edit it first." >&2; exit 1; }
set -a; . "$ENV_FILE"; set +a
: "${POSTGRES_PASSWORD:?set POSTGRES_PASSWORD in .env}"
: "${DESKBUDDY_KEY:?set DESKBUDDY_KEY in .env (same value as DESKBUDDY_KEY in firmware/include/secrets.h)}"
LLM_API_KEY="${LLM_API_KEY:-ollama}"       # Ollama ignores it; for Groq put your gsk_... key in .env

PG_HOST=postgres; PG_PORT=5432; MQTT_HOST=mosquitto
if [ "${HOSTS_LOCAL:-0}" = 1 ]; then PG_HOST=127.0.0.1; PG_PORT="${PG_PORT_LOCAL:-5432}"; MQTT_HOST=127.0.0.1; fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# JSON-escape a value
esc() { python3 -c 'import json,sys; print(json.dumps(sys.argv[1]))' "$1"; }

cat > "$WORK/credentials.json" <<EOF
[
  {"id": "deskbuddy-key", "name": "DeskBuddy device key", "type": "httpHeaderAuth",
   "data": {"name": "X-DeskBuddy-Key", "value": $(esc "$DESKBUDDY_KEY")}},
  {"id": "deskbuddy-llm", "name": "LLM API key", "type": "httpHeaderAuth",
   "data": {"name": "Authorization", "value": $(esc "Bearer $LLM_API_KEY")}},
  {"id": "deskbuddy-postgres", "name": "DeskBuddy Postgres", "type": "postgres",
   "data": {"host": "$PG_HOST", "port": $PG_PORT, "database": "deskbuddy", "user": "n8n",
            "password": $(esc "$POSTGRES_PASSWORD"), "ssl": "disable", "allowUnauthorizedCerts": false,
            "sshTunnel": false}},
  {"id": "deskbuddy-mqtt", "name": "DeskBuddy MQTT", "type": "mqtt",
   "data": {"protocol": "mqtt", "host": "$MQTT_HOST", "port": 1883, "username": "", "password": "",
            "clean": true, "clientId": "", "ssl": false}}
]
EOF

mkdir "$WORK/workflows"
for f in workflows/*.json; do
  if [ "${HOSTS_LOCAL:-0}" = 1 ]; then
    sed -e 's#http://speaches:8000#http://127.0.0.1:8000#g' -e 's#http://ollama:11434#http://127.0.0.1:11434#g' "$f" > "$WORK/workflows/$(basename "$f")"
  else
    cp "$f" "$WORK/workflows/"
  fi
done

# LLM_URL / LLM_MODEL in .env replace llmUrl / llmModel in the voice workflow's Config node
if [ -n "${LLM_URL:-}" ] || [ -n "${LLM_MODEL:-}" ]; then
  python3 - "$WORK/workflows/1-deskbuddy-voice.json" <<'PY'
import json, os, re, sys
wf = json.load(open(sys.argv[1]))
node = next(n for n in wf["nodes"] if n["name"] == "Config")
code = node["parameters"]["jsCode"]
for key, env in (("llmUrl", "LLM_URL"), ("llmModel", "LLM_MODEL")):
    if os.environ.get(env):
        code, n = re.subn(r"^(\s*%s: )'[^']*'" % key, lambda m: m.group(1) + json.dumps(os.environ[env]), code, flags=re.M)
        if n != 1: sys.exit(f"setup-n8n.sh: could not set {key} in the Config node")
node["parameters"]["jsCode"] = code
json.dump(wf, open(sys.argv[1], "w"), indent=2)
PY
  echo "LLM: ${LLM_URL:-(workflow default)}  model ${LLM_MODEL:-(workflow default)}"
fi

if [ -n "${N8N_CMD:-}" ]; then
  n8n() { "$N8N_CMD" "$@"; }
  IN="$WORK"
else
  chmod -R a+rX "$WORK"   # the n8n user inside the container must be able to read it
  docker compose cp "$WORK/." n8n:/tmp/deskbuddy-setup >/dev/null
  n8n() { docker compose exec -T n8n n8n "$@"; }
  IN=/tmp/deskbuddy-setup
fi

echo "importing credentials..."
n8n import:credentials --input="$IN/credentials.json"
echo "importing workflows..."
n8n import:workflow --separate --input="$IN/workflows"
for id in deskbuddy-voice deskbuddy-say deskbuddy-reminders; do
  n8n publish:workflow --id="$id"
done

if [ -z "${N8N_CMD:-}" ]; then
  docker compose exec -T -u root n8n rm -rf /tmp/deskbuddy-setup || true
fi
echo "done. n8n picks the workflows up within a few seconds."
echo "Open http://${LAN_IP:-localhost}:5678, create the owner account, then edit your name and city in the"
echo "'Config' node of 'DeskBuddy - Voice assistant' and the 'Brief config' node of 'DeskBuddy - Reminders, brief, events'."
