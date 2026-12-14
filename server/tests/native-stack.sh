#!/bin/bash
# Runs the DeskBuddy server stack on a Mac WITHOUT Docker, for testing only:
#   Postgres   - the binaries bundled in the `pgserver` pip package, port 5433
#   MQTT       - amqtt (a small Python broker), port 1883
#   wake word  - the real server/wakeword/wake_server.py with the Hey Jarvis model, udp 7777
#   speech     - tests/speech_standin.py (real faster-whisper, Mac `say` voice), port 8000
#   LLM        - the Ollama already running on this Mac, port 11434
#   n8n        - installed with npm, port 5678, workflows imported by ../setup-n8n.sh
# Everything it installs or writes is in <project>/.tools. The real stack is `docker compose up`.
#
#   ./native-stack.sh install | start | stop | status | test      (test = tests/e2e.sh against this stack)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
T="$ROOT/.tools"
RUN="$T/run"
PY="$T/venv/bin/python"
PGBIN="$T/venv/lib/python3.11/site-packages/pgserver/pginstall/bin"
mkdir -p "$RUN"

n8n_env() {
  export N8N_USER_FOLDER="$T/n8n-data" DB_TYPE=postgresdb DB_POSTGRESDB_HOST=127.0.0.1 DB_POSTGRESDB_PORT=5433
  export DB_POSTGRESDB_DATABASE=n8n DB_POSTGRESDB_USER=n8n DB_POSTGRESDB_PASSWORD=unused
  export N8N_ENCRYPTION_KEY=native-test-only-key GENERIC_TIMEZONE=Asia/Kolkata TZ=Asia/Kolkata
  export N8N_SECURE_COOKIE=false N8N_DIAGNOSTICS_ENABLED=false N8N_VERSION_NOTIFICATIONS_ENABLED=false
  export N8N_TEMPLATES_ENABLED=false N8N_PERSONALIZATION_ENABLED=false N8N_PORT=5678 N8N_LISTEN_ADDRESS=127.0.0.1
  export WEBHOOK_URL=http://127.0.0.1:5678/
  export -p | grep -E " (N8N_|DB_|GENERIC_TIMEZONE|TZ=|WEBHOOK_URL)" > "$RUN/n8n.env"   # for e2e.sh
}

spawn() {   # spawn <name> <command...>   (background, pid + log in .tools/run)
  local name=$1; shift
  if [ -f "$RUN/$name.pid" ] && kill -0 "$(cat "$RUN/$name.pid")" 2>/dev/null; then echo "$name already running"; return; fi
  nohup "$@" > "$RUN/$name.log" 2>&1 &
  echo $! > "$RUN/$name.pid"
  echo "$name started (pid $!, log $RUN/$name.log)"
}

case "${1:-}" in
install)
  [ -x "$PY" ] || python3 -m venv "$T/venv"
  "$PY" -m pip install -q pgserver amqtt "openwakeword==0.6.0" onnxruntime "paho-mqtt>=2.0" numpy faster-whisper \
    python-multipart starlette uvicorn pillow
  "$PY" -c "import openwakeword.utils as u; u.download_models(['hey_jarvis'])"
  mkdir -p "$T/n8n" && (cd "$T/n8n" && npm install n8n --ignore-scripts --no-audit --no-fund --cache "$T/npm-cache")
  ;;
start)
  if [ ! -d "$T/pgdata" ]; then
    "$PGBIN/initdb" -D "$T/pgdata" -U n8n --auth=trust -E UTF8 > /dev/null
    FRESH=1
  fi
  "$PGBIN/pg_ctl" -D "$T/pgdata" status > /dev/null 2>&1 ||
    "$PGBIN/pg_ctl" -D "$T/pgdata" -l "$RUN/postgres.log" -o "-p 5433 -c listen_addresses=127.0.0.1 -c timezone=Asia/Kolkata -k /tmp" -w start > /dev/null
  if [ "${FRESH:-0}" = 1 ]; then
    "$PGBIN/createdb" -h 127.0.0.1 -p 5433 -U n8n n8n
    "$PGBIN/psql" -h 127.0.0.1 -p 5433 -U n8n -d postgres -q -v ON_ERROR_STOP=1 -f "$ROOT/server/init/01-deskbuddy.sql"
  fi
  echo "postgres up on 5433"

  cat > "$RUN/amqtt.yaml" <<EOF
listeners:
  default:
    type: tcp
    bind: 127.0.0.1:1883
plugins:
  amqtt.plugins.authentication.AnonymousAuthPlugin:
    allow_anonymous: true
EOF
  spawn broker "$T/venv/bin/amqtt" -c "$RUN/amqtt.yaml"
  spawn speech "$T/venv/bin/uvicorn" speech_standin:app --app-dir "$HERE" --host 127.0.0.1 --port 8000
  MQTT_HOST=127.0.0.1 WAKE_MODEL="${WAKE_MODEL:-hey_jarvis}" spawn wakeword "$PY" -u "$ROOT/server/wakeword/wake_server.py"

  n8n_env
  printf 'POSTGRES_PASSWORD=unused\nDESKBUDDY_KEY=%s\n' "${DESKBUDDY_KEY:-sim-device-key}" > "$RUN/native.env"
  ENV_FILE="$RUN/native.env" HOSTS_LOCAL=1 PG_PORT_LOCAL=5433 N8N_CMD="$T/n8n/node_modules/.bin/n8n" "$HERE/../setup-n8n.sh"
  spawn n8n "$T/n8n/node_modules/.bin/n8n" start
  for _ in $(seq 60); do curl -s -o /dev/null http://127.0.0.1:5678/healthz && break; sleep 1; done
  curl -s -o /dev/null -w "n8n health: %{http_code}\n" http://127.0.0.1:5678/healthz
  ;;
stop)
  for name in n8n wakeword speech broker; do
    [ -f "$RUN/$name.pid" ] && kill "$(cat "$RUN/$name.pid")" 2>/dev/null && echo "$name stopped"
    rm -f "$RUN/$name.pid"
  done
  "$PGBIN/pg_ctl" -D "$T/pgdata" -m fast stop > /dev/null 2>&1 && echo "postgres stopped" || true
  ;;
status)
  for name in broker speech wakeword n8n; do
    if [ -f "$RUN/$name.pid" ] && kill -0 "$(cat "$RUN/$name.pid")" 2>/dev/null; then echo "$name: running"; else echo "$name: stopped"; fi
  done
  "$PGBIN/pg_ctl" -D "$T/pgdata" status 2>/dev/null | head -1 || echo "postgres: stopped"
  ;;
test)
  exec "$HERE/e2e.sh" native
  ;;
*)
  echo "usage: $0 install | start | stop | status | test" >&2
  exit 2
  ;;
esac
