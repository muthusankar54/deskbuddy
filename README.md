# DeskBuddy: an open-source ESP32 voice desk assistant powered by n8n

![The OLED face going through one question: idle, listening, thinking, speaking](docs/images/hero.png)

<sub>Every screen in this README was drawn by the real firmware and the real U8g2 display code, captured from the desktop simulator in `firmware/sim/`.</sub>

Say **"Hey Buddy"**. It blips, the OLED dots stretch with your voice, it stops listening when you stop talking, the dots bounce while it thinks, and then it speaks the reply.
It sets and cancels reminders, answers weather questions, gives a spoken morning brief at 08:30, and shows **"Hey Alice! Time for water break"** with an animation every hour from 7 AM to 11 PM.
The button still works as push-to-talk if the wake-word service is down.

Everything on the server is open source: n8n, Postgres, Mosquitto, openWakeWord, Speaches (faster-whisper and Kokoro) and Ollama.
Groq is an optional free hosted LLM if your PC is too slow for a local model.

**Contents:** [Features](#features) · [How it works](#how-it-works) · [Example conversations](#example-conversations) · [Screens](#screens) · [1. Parts](#1-parts) · [2. Wiring](#2-wiring) · [3. Server setup](#3-server-setup-any-always-on-pc-or-mini-pc-with-docker) · [4. Firmware](#4-firmware) · [5. API examples](#5-api-examples-curl-and-mqtt) · [6. Tests](#6-tests) · [7. Troubleshooting](#7-troubleshooting) · [8. Hardening](#8-hardening-if-you-ever-expose-it-beyond-your-lan) · [9. Ideas](#9-ideas-for-later) · [License](#license)

---

## Features

- **Wake word, "Hey Buddy"** (or the pretrained "Hey Jarvis" on day one), detected by openWakeWord on your own PC. No audio leaves your LAN.
- **Push-to-talk button** as a fallback, and at night.
- **Reminders by voice**: one-off ("in 20 minutes", "at 6 pm", "on Friday at 4 pm") and repeating ("every day at 9", "every 30 minutes", "every Monday at 10 am"); list them, cancel one or all. Times are worked out by plain rules, not the LLM, so they are always right.
- **Delivered even if the device was offline**: MQTT keeps the session and uses QoS 1, so a reminder that came due during a Wi-Fi drop shows when it reconnects.
- **Hourly water break** from 07:00 to 22:00 with an animated glass; tap to log a glass, then ask "how much water did I drink today?".
- **Spoken morning brief** at 08:30: weather for your city and today's reminders.
- **Open questions** ("will it rain tomorrow?") go to a local LLM (Ollama, `qwen2.5:3b`) or Groq.
- **Animated OLED face**: idle eyes, listening bars that follow your voice, thinking dots, speaking bars, happy and sad moods, night mode, battery gauge, clock and weather line.
- **Battery powered** (1S Li-ion with a TP4056 charger), about 8–10 hours while listening.
- **Tested without the hardware**: a desktop simulator runs the real firmware code (17 scenarios, 156 checks) and an end-to-end test drives it against the real server stack.

## How it works

```mermaid
flowchart LR
  subgraph Desk["On your desk"]
    ESP["ESP32-S3<br/>OLED · mic · speaker · button"]
  end
  subgraph PC["Your PC or mini PC (Docker)"]
    WW["wakeword<br/>openWakeWord"]
    MQ["Mosquitto<br/>MQTT broker"]
    N8N["n8n<br/>3 workflows"]
    SP["Speaches<br/>faster-whisper STT<br/>Kokoro TTS"]
    PG[("Postgres<br/>reminders, events,<br/>history")]
    LLM["Ollama qwen2.5:3b<br/>or Groq"]
  end
  ESP -- "idle mic audio (UDP)" --> WW
  WW -- "deskbuddy/wake" --> MQ
  MQ -- "wake, notify" --> ESP
  ESP -- "acks: deskbuddy/event" --> MQ
  ESP -- "WAV question (HTTP)" --> N8N
  N8N -- "WAV reply + X-Reply-Text" --> ESP
  N8N <--> SP
  N8N <--> PG
  N8N <-- "open questions only" --> LLM
  N8N -- "deskbuddy/notify" --> MQ
  MQ -- "deskbuddy/event" --> N8N
```

### One voice question

```mermaid
sequenceDiagram
  autonumber
  actor You
  participant D as DeskBuddy (ESP32)
  participant W as wakeword
  participant N as n8n voice workflow
  participant S as Speaches
  participant L as LLM
  You->>D: "Hey Buddy"
  D->>W: mic audio over UDP (idle)
  W-->>D: MQTT deskbuddy/wake (score 0.87)
  D->>You: blip, listening bars
  You->>D: "Remind me to check the oven in 1 minute"
  Note over D: stops after 0.9 s of silence (8 s max)
  D->>N: POST /webhook/deskbuddy/voice (WAV, X-DeskBuddy-Key)
  N->>S: speech to text
  N->>N: Understand: rules for reminders, water, clock
  alt open question (weather, chat)
    N->>L: prompt with context
    L-->>N: reply text
  end
  N->>S: text to speech (Kokoro)
  N-->>D: WAV + X-Reply-Text
  D->>You: "Okay, I'll remind you to check the oven in 1 minute."
```

### A reminder coming due

```mermaid
sequenceDiagram
  autonumber
  participant P as Postgres
  participant R as n8n reminders workflow
  participant M as Mosquitto
  participant D as DeskBuddy
  actor You
  loop every minute
    R->>P: due reminders?
  end
  R->>M: deskbuddy/notify {"title":"Reminder","text":"Check the oven","speak":true} (QoS 1)
  M->>D: delivered now, or when it reconnects
  D->>You: chime, reminder screen, spoken text
  You->>D: tap
  D->>M: deskbuddy/event {"type":"reminder_ack"}
  M->>R: event
  R->>P: store the ack
```

The three n8n workflows are in `server/workflows/`:

| Workflow | Does |
|---|---|
| **DeskBuddy - Voice assistant** (`1-deskbuddy-voice.json`) | Webhook `POST /webhook/deskbuddy/voice`: speech to text, the *Understand* rules, the LLM only when needed, Postgres, text to speech |
| **DeskBuddy - Say** (`2-deskbuddy-say.json`) | Webhook `GET /webhook/deskbuddy/say?text=...`: speaks any text, for testing and for other automations |
| **DeskBuddy - Reminders, brief, events** (`3-deskbuddy-reminders.json`) | Every minute: pushes due reminders over MQTT; 08:30 morning brief; stores acks from `deskbuddy/event` |

## Example conversations

These are real replies, taken from the test runs (the time-dependent parts change with the clock):

| You say | DeskBuddy says |
|---|---|
| "Remind me to check the oven in 2 minutes" | "Okay, I'll remind you to check the oven in 2 minutes." |
| "Remind me to call Amma at 6 pm" | "Okay, I'll remind you to call Amma at 6 PM." |
| "Remind me to call the bank at five" (said at 8 pm) | "Okay, I'll remind you to call the bank at 5 PM tomorrow." |
| "Remind me on Friday at 4 pm to submit the report" | "Okay, I'll remind you to submit the report at 4 PM on Friday." |
| "Every day at 9 remind me to stretch" | "Okay, every day at 9 AM I'll remind you to stretch." |
| "Every 30 minutes remind me to stand up" | "Okay, every 30 minutes I'll remind you to stand up, starting at 8:40 PM." |
| "Every Monday at 10 am remind me to water the plants" | "Okay, every Monday at 10 AM I'll remind you to water the plants." |
| "Remind me to call the bank" (no time) | "When should I remind you? Say it like: remind me to call the bank at 5 pm." |
| "Cancel the bank reminder" | "Okay, I cancelled the reminder to call the bank." |
| "Cancel all my reminders" | "Okay, I cancelled all 3 reminders." |
| "How much water did I drink today?" | "You've logged 3 glasses of water today." |
| "What time is it?" | "It's 8:10 PM." |
| "What's the date?" | "It's Sunday, 13 December." |
| "Will it rain today?" (LLM) | "It's 27 degrees and partly cloudy. No rain today!" |

At 08:30 the morning brief starts like this: *"Good morning Alice. Today in Mumbai it's 19 to 28 degrees. You have 2 reminders: ..."*

How times are read:
- "at 5" with no am/pm means the next 5 o'clock while you are awake (07:00–23:00): said at 8 pm, that is 5 pm tomorrow. The spoken confirmation always names the time it stored.
- "every day at 9" means 9 in the morning; "tomorrow" with no time means 9 am.
- A reminder needs a time. Without one, Buddy asks when and stores nothing.

## Screens

| | | |
|:-:|:-:|:-:|
| ![Boot](docs/images/boot.png)<br/>Boot | ![Idle face with clock, weather and battery](docs/images/idle.png)<br/>Idle: clock, weather, battery | ![Listening bars](docs/images/listening.png)<br/>Listening (bars follow your voice) |
| ![Thinking dots](docs/images/thinking.png)<br/>Thinking | ![Speaking with caption](docs/images/speaking.png)<br/>Speaking, with a scrolling caption | ![Happy face](docs/images/happy.png)<br/>Happy |
| ![Reminder](docs/images/reminder.png)<br/>Reminder | ![Long reminder, page 1](docs/images/reminder-long.png)<br/>Long reminder, page 1 | ![Long reminder, page 2](docs/images/reminder-long-page2.png)<br/>…page 2 (turns every 3.5 s) |
| ![Water break, start](docs/images/water-a.png)<br/>Water break | ![Water break, filling](docs/images/water-b.png)<br/>Glass filling | ![Water break, full](docs/images/water-c.png)<br/>Full glass |
| ![Night mode](docs/images/night.png)<br/>Night (23:00–07:00) | ![Low battery](docs/images/battery-low.png)<br/>Low battery | ![No Wi-Fi](docs/images/error.png)<br/>No Wi-Fi |

---

## 1. Parts

| Part | Notes |
|---|---|
| ESP32-S3 DevKitC-1 **N16R8** | Needs PSRAM. A classic ESP32 or C3 won't work with this firmware. |
| 0.96" SSD1306 or 1.3" SH1106 OLED, 128×64, I2C | Set `OLED_SH1106 1` in `config.h` for the 1.3" one. |
| INMP441 I2S microphone | |
| MAX98357A I2S amplifier + 4–8 Ω, 2–3 W speaker | A 28–40 mm speaker sounds fine. |
| TP4056 module **with protection** (the 6-pin one with OUT+/OUT−, DW01 chip) | |
| 1S Li-ion/LiPo, 1000–2000 mAh | |
| 3.3 V LDO, **≥500 mA**, low dropout: ME6211, RT9080 or XC6220 | Don't use an AMS1117 or HT7333 (see power notes). |
| 470–1000 µF electrolytic + 100 nF ceramic capacitor ×2 | Handles Wi-Fi and speaker current spikes. |
| 2× 100 kΩ resistors | Battery voltage divider. |
| Tactile push button, slide switch | |

## 2. Wiring

| From | To (ESP32-S3) |
|---|---|
| OLED SDA / SCL / VCC / GND | GPIO 8 / GPIO 9 / 3V3 / GND |
| INMP441 SCK / WS / SD | GPIO 4 / GPIO 5 / GPIO 6 |
| INMP441 L/R, GND / VDD | GND / 3V3 |
| MAX98357A BCLK / LRC / DIN | GPIO 15 / GPIO 16 / GPIO 7 |
| MAX98357A SD (mute) | GPIO 17 |
| MAX98357A VIN / GND | **battery rail (TP4056 OUT+)** / GND |
| Button | GPIO 2 ↔ GND (internal pull-up) |
| Battery sense | OUT+ → 100 kΩ → **GPIO 1** → 100 kΩ → GND |

### Power path

```
USB-C ─▶ TP4056 (charge + protect) ─OUT+─▶ switch ─┬─▶ MAX98357A VIN
                                                   ├─▶ 100k/100k divider ─▶ GPIO1
                                                   └─▶ LDO 3.3V ─┬─▶ ESP32 3V3 pin
                                                                 └─ 1000µF + 100nF ─▶ GND
```

Power notes:
- **Don't feed the battery into the board's 5V pin.** The onboard AMS1117 needs about 1.1 V of headroom, so the ESP32 browns out once the battery drops below about 4.3 V.
- The amp runs directly from the battery (2.5–5.5 V), so speaker peaks don't load the 3.3 V regulator.
- **Turn the battery switch off when flashing over USB**, so two regulators aren't driving 3V3 at once.
- Listening for "Hey Buddy" keeps Wi-Fi fully awake and streaming, so it draws about 120–180 mA and a 1500 mAh cell lasts roughly 8–10 hours. It's a desk device that charges off USB; it won't last days on battery.
- For full battery range, swap the LDO for a buck-boost such as a TPS63020 module.

## 3. Server setup (any always-on PC or mini PC with Docker)

```bash
git clone https://github.com/muthusankar54/deskbuddy.git
cd deskbuddy/server
cp .env.example .env          # set passwords, DESKBUDDY_KEY and your PC's LAN IP
docker compose up -d --build  # n8n, postgres, mosquitto, speaches, wakeword
# fully local LLM (optional, not on a Mac - see below):
docker compose --profile local-llm up -d
docker compose exec ollama ollama pull qwen2.5:3b
```

A quick way to make a long random `DESKBUDDY_KEY`: `openssl rand -hex 24`.

Download the speech models (one time, on the same machine; each takes a few minutes):

```bash
curl -X POST http://localhost:8000/v1/models/Systran/faster-distil-whisper-small.en
curl -X POST http://localhost:8000/v1/models/speaches-ai/Kokoro-82M-v1.0-ONNX
```

**On a Mac, don't use the Ollama container.** Docker on a Mac cannot use the GPU; measured on an Apple Silicon Mac, `qwen2.5:3b` in the container took about 50 s per answer, close to the device's 60 s limit. Install Ollama on the Mac itself (`ollama pull qwen2.5:3b`), skip the `local-llm` profile, and put this in `.env` before running `setup-n8n.sh`; answers then take 15–20 s:

```
LLM_URL=http://host.docker.internal:11434/v1/chat/completions
```

### n8n

```bash
./setup-n8n.sh
```

This creates the four credentials from `.env`, imports the three workflows already linked to them, and publishes (activates) them. Then:

1. Open `http://<LAN_IP>:5678` and create the owner account.
2. Open **DeskBuddy - Voice assistant → Config** and edit your name, city/lat/lon, and models.
3. Open **DeskBuddy - Reminders, brief, events → Brief config** and set the same name, city and lat/lon for the morning brief.

To do it by hand instead, create these credentials, import the three files in `server/workflows/`, re-select the credentials on each node, and publish the workflows:
- **DeskBuddy device key**, type *Header Auth*: name `X-DeskBuddy-Key`, value the same string as `DESKBUDDY_KEY` in `secrets.h`
- **LLM API key**, type *Header Auth*: name `Authorization`, value `Bearer ollama` (Ollama ignores it) or `Bearer gsk_...` for Groq
- **DeskBuddy Postgres**, type *Postgres*: host `postgres`, database `deskbuddy`, user `n8n`, password from `.env`
- **DeskBuddy MQTT**, type *MQTT*: host `mosquitto`, port `1883`

### Switching the LLM

Set `LLM_URL` and `LLM_MODEL` in `.env` and run `./setup-n8n.sh` again, or edit the `Config` node by hand:

| | `llmUrl` | `llmModel` | speed on a typical laptop CPU |
|---|---|---|---|
| Ollama (local, open source) | `http://ollama:11434/v1/chat/completions` | `qwen2.5:3b` | 15–20 s with Ollama on the Mac itself; about 50 s in the container on a Mac (no GPU) |
| Groq (free tier, hosted) | `https://api.groq.com/openai/v1/chat/completions` | `llama-3.3-70b-versatile` | about 1 s |

For Groq, also put `LLM_API_KEY=gsk_...` in `.env` and run `./setup-n8n.sh` again.
The device waits up to 60 s (`VOICE_TIMEOUT_MS`).

Reminders, the water count and the clock don't use the LLM at all. The **Understand** node works them out with plain rules, so "remind me at 5" always lands on the right day and answers come back in 2–3 s. In testing, the small local model stored a 5 pm reminder for a time already past and saved "every day at 9" twice at 7 pm, so it now only answers open questions such as the weather. The rules are in `server/workflows/src/understand.js`; after editing, run `python3 server/workflows/src/build.py` and `./setup-n8n.sh`.

### Wake word: "Hey Buddy"

There is no ready-made open-source "Hey Buddy" model for openWakeWord, so you train one. It's free, needs no recordings of your own voice, and takes about an hour:

1. Open the openWakeWord GitHub repo, find the README's *Training New Models* section, and open the Google Colab notebook.
2. Enter the phrase `hey buddy` and run all cells. It generates thousands of synthetic voices saying it, mixes in noise, and trains.
3. Download the resulting `hey_buddy.onnx` into `server/wakeword/models/`.
4. In `server/.env` set `WAKE_MODEL=/models/hey_buddy.onnx`, then `docker compose up -d --build wakeword`.
5. `docker compose logs -f wakeword` shows `wake word from 192.168.x.x (score 0.87)` each time it hears you.

Until then the stack ships with the pretrained **"Hey Jarvis"** model, so you can test the whole flow on day one by saying "Hey Jarvis".

How the listening works, and its limits:
- While idle, the ESP32 sends mic audio (about 32 KB/s) **only to the wakeword container on your PC**. That container checks each 80 ms of audio for the phrase in memory and keeps nothing. No audio goes to speech-to-text or the LLM until "Hey Buddy" is detected.
- After the wake word it records until you stop talking (0.9 s of silence) or 8 s, and gives up after 4 s if you say nothing.
- It stops listening from 11 PM to 7 AM (`WAKE_AT_NIGHT 0`), and while it is talking, thinking, or showing a reminder. The button still works at night.
- Wrong wake-ups: raise `WAKE_THRESHOLD` (0.6–0.7). Missed wake-ups: lower it (0.4), or train again with more steps in the notebook.
- Fully on-device detection (no streaming at all) is possible with a microWakeWord model, but it needs porting TensorFlow Lite Micro into this firmware. That's the next upgrade if you want it.

## 4. Firmware

1. Install VS Code + the PlatformIO extension.
2. Copy the secrets template and fill it in: Wi-Fi (2.4 GHz), `N8N_BASE`, `DESKBUDDY_KEY`, `MQTT_HOST`, lat/lon. `secrets.h` is git-ignored, so your passwords never get committed.
   ```bash
   cp firmware/include/secrets.example.h firmware/include/secrets.h
   ```
3. Check the pins and options in `firmware/include/config.h`.
4. `pio run -t upload`, then `pio device monitor`.

### Using it

| Action | What happens |
|---|---|
| Say "Hey Buddy", then your request | Blip → listening dots → thinking → spoken reply |
| Hold the button and speak (up to 8 s) | Same, without the wake word (fallback) |
| Every hour, 07:00–22:00 | "Hey Alice! Time for water break": flashing border, glass filling, spoken reminder |
| Tap during the water screen | Logged as a glass, so "how much water did I drink today?" works |
| Ignore the water screen | Chimes again at 5 min, clears at 10 min. The next one is still 1 h after this one |
| Ignore another reminder | Auto-dismisses after 2 min |

Things to say: "Remind me to call amma at 6 pm" · "Remind me in 20 minutes to check the oven" · "Every day at 9 remind me to stretch" · "Remind me on Friday at 4 pm to submit the report" · "What reminders do I have?" · "Cancel the rent reminder" · "Cancel all my reminders" · "I just drank a glass of water" · "How much water did I drink today?" · "What time is it?" · "Will it rain tomorrow?"

- Long reminders and the morning brief show three lines at a time and turn the page every 3.5 s.
- A reminder that comes due while the device is briefly offline is delivered when it reconnects.

### Tuning

| Symptom | Fix (`config.h`) |
|---|---|
| Recording is silent | `MIC_USE_RIGHT 1`, or check INMP441 L/R is tied to GND |
| Too quiet / clipping | `MIC_SHIFT` 12 (louder) … 16 (quieter) |
| Speaker too loud / distorted | `SPEAKER_VOLUME` |
| Indian-English names misheard, or you speak Tamil/Hindi | Config node: `sttModel: 'Systran/faster-whisper-small'`, `sttLanguage: ''` (download that model first) |
| Change your name, sleep or wake time | `USER_NAME`, `SLEEP_HOUR`, `WAKE_HOUR` |
| Water interval | `WATER_INTERVAL_MIN` (60) |
| Cuts you off mid-sentence after "Hey Buddy" | `VAD_SILENCE_MS` 1200, or lower `VAD_NOISE_FACTOR` |
| Keeps listening after you stop (noisy room) | raise `VAD_NOISE_FACTOR` / `VAD_MIN_RMS` |
| Sends an empty request after "Hey Buddy" when you say nothing | raise `VAD_BLIP_GUARD_MS` (the mic is hearing the blip for longer) |

## 5. API examples (curl and MQTT)

Run these on the server. `KEY` is your `DESKBUDDY_KEY`; every webhook answers **403** without it.

**Make the server say something** (`GET /webhook/deskbuddy/say`). It returns a WAV, with the text in the `X-Reply-Text` header:

```bash
KEY=your-device-key
curl -s -D - -o hello.wav -H "X-DeskBuddy-Key: $KEY" \
  "http://localhost:5678/webhook/deskbuddy/say?text=Hello%20from%20DeskBuddy"
afplay hello.wav     # macOS; aplay hello.wav on Linux
```

**Ask a question the way the ESP32 does** (`POST /webhook/deskbuddy/voice`, a WAV body):

```bash
# make a test question with the TTS itself
curl -s http://localhost:8000/v1/audio/speech -H 'Content-Type: application/json' \
  -d '{"model":"speaches-ai/Kokoro-82M-v1.0-ONNX","voice":"af_heart","input":"Remind me to call the bank at five pm","response_format":"wav"}' -o ask.wav
# send it like the ESP32 does
curl -s -D - -o reply.wav -X POST http://localhost:5678/webhook/deskbuddy/voice \
  -H "X-DeskBuddy-Key: $KEY" -H 'Content-Type: audio/wav' --data-binary @ask.wav
# expect: HTTP 200, an X-Reply-Text header such as
#   X-Reply-Text: Okay%2C%20I'll%20remind%20you%20to%20call%20the%20bank%20at%205%20PM.
# and reply.wav plays the same sentence. Check the reminder was stored:
docker compose exec postgres psql -U n8n -d deskbuddy -c 'select * from reminders;'
```

**MQTT topics:**

| Topic | Direction | Payload example |
|---|---|---|
| `deskbuddy/notify` | n8n → device | `{"type":"reminder","title":"Reminder","text":"Stand-up call","speak":true}` |
| `deskbuddy/event` | device → n8n | `{"type":"reminder_ack","text":"Stand-up call"}` or `{"type":"water_ack"}` |
| `deskbuddy/status` | device → broker (retained) | `{"online":true}`, and `{"online":false}` as the last will |
| `deskbuddy/wake` | wakeword → device | sent when the wake word is heard |

Push a notice to the device from anything on your LAN (Home Assistant, a cron job, another n8n flow). Use QoS 1 so it waits for the device if it is offline:

```bash
docker compose exec mosquitto mosquitto_pub -q 1 -t deskbuddy/notify \
  -m '{"title":"Test","text":"Hello from n8n","speak":true}'
# a silent one (screen only)
docker compose exec mosquitto mosquitto_pub -q 1 -t deskbuddy/notify \
  -m '{"title":"Build","text":"CI passed on main","speak":false}'
# watch what the device sends back
docker compose exec mosquitto mosquitto_sub -v -t 'deskbuddy/#'
```

## 6. Tests

Checked on 13–14 Dec 2026 on a Mac, without the hardware:

| What | Result | How to run it |
|---|---|---|
| Firmware compiles for the ESP32-S3 (PlatformIO, espressif32 6.13) | builds, 15% of flash, 26% of RAM | `pio run` in `firmware/` |
| The firmware's behaviour, on a simulated board | 17 scenarios, 156 checks pass | `firmware/sim/build.sh`, then `firmware/sim/build/test_offline <scenario>` |
| The reminder rules | 61 checks pass | `node server/tests/test_understand.js` |
| Device and server together, no Docker | 20 checks pass | `server/tests/native-stack.sh test` |
| Device and server together, Docker stack | 19 of 20 in the one clean run; see below | `server/tests/e2e.sh` |

Run the simulator and make the screen pictures yourself:

```bash
firmware/sim/build.sh
firmware/sim/build/test_offline               # lists the scenarios
firmware/sim/build/test_offline reminder out  # runs one; screens go to out/
python3 firmware/sim/shots.py out             # out/screens.png, one sheet of every screen
```

**The simulator** (`firmware/sim/`) compiles the real `firmware/src` files for the PC against stand-ins for the board: a clock that can run a day in seconds, a button, a battery, a microphone you feed recordings, a speaker that records what is played (and that the microphone can hear), and the real U8g2 drawing code, so the screens it saves are what the OLED shows. The scenarios cover boot, the idle face, the wake word, push-to-talk, the 8 s limit, a noisy room, reminders, the water break over 26 hours (16 a day, on the hour, none from 23:00 to 07:00), night mode, no clock, the battery gauge, every error path, WAV formats, and reconnecting.

**The end-to-end test** runs the same firmware code in real time against a running stack: it streams "Hey Jarvis" to the wake-word service, asks questions, sets a reminder by voice, waits for n8n to push it, taps to acknowledge, logs water, receives a morning brief, and then checks Postgres.

Defects these tests found and fixed:
- After "Hey Buddy" the microphone heard the device's own blip and took it for speech, so silence was sent as a request, and a pause of 0.9 s before speaking ended the recording.
- More than three reminders due in the same minute were dropped (now eight are held).
- Reminders due while the device was offline or waiting over 45 s for an answer were lost (MQTT now keeps the session and uses QoS 1).
- Curly quotes, dashes and ° from the LLM showed as garbage; long reminders were cut off after four lines.
- The small local LLM stored wrong reminder times and gave empty answers (reminders are now worked out by rules).
- n8n 2.x asks for Postgres 17 (the compose file had 16).

**The Docker stack** (`docker compose up`, the real Speaches, Kokoro, Mosquitto, n8n 2.50.9 and Postgres 17 containers) was run on 13 Dec 2026:
- The wakeword image builds and hears "Hey Jarvis" over UDP; both speech model names are right; `setup-n8n.sh` works inside Docker on the first run.
- `server/tests/e2e.sh` passed 19 of 20 checks. The one failure was the weather question: the Ollama container took over 60 s (see the Mac note in section 3). With `LLM_URL` pointing at Ollama on the Mac, the same question sent straight to the voice webhook answered in 15–22 s.
- A full 20 of 20 run on Docker is still owed: the two later runs were spoiled when the Mac went to sleep mid-test. Run it with the Mac awake and plugged in.
- Mosquitto holds a reminder for an offline device: one published while no device was connected showed on the device as soon as it reconnected.
- Run after 11 pm, the test sets the simulated device's clock to midday, because the firmware does not listen for the wake word at night.

**Not tested yet:**
- **Real hardware.** Wiring, microphone level, speaker loudness, how well the wake word hears you across a room, and battery life need the board. The blip fix assumes the mic hears the speaker; `VAD_BLIP_GUARD_MS` is the knob.
- **A trained "Hey Buddy" model.** Only the pretrained "Hey Jarvis" was tested.
- Battery percentages come from a rough voltage curve. Calibrate `BAT_DIVIDER` against a multimeter.

## 7. Troubleshooting

| Problem | Check |
|---|---|
| The screen shows the error face after you speak | Is n8n reachable from the device's network? `curl http://<LAN_IP>:5678/healthz` from another machine should print `{"status":"ok"}`. `N8N_BASE` must be the LAN IP, never `localhost`. |
| Every webhook returns 403 | `DESKBUDDY_KEY` in `secrets.h`, `server/.env` and the n8n *DeskBuddy device key* credential must be the same string. Run `./setup-n8n.sh` again after changing `.env`. |
| Webhook returns 404 | The workflows are not published. Run `./setup-n8n.sh`, or open each workflow in n8n and publish it. |
| "Hey Jarvis" / "Hey Buddy" never wakes it | `docker compose logs -f wakeword` should show audio arriving from the device's IP. If not, check that UDP port 7777 on the PC is not blocked by its firewall. If audio arrives but no score, lower `WAKE_THRESHOLD`. Remember it does not listen 23:00–07:00. |
| Reply takes over a minute, or the device gives up | The LLM is too slow. On a Mac use Ollama on the Mac (`LLM_URL`, section 3), or switch to Groq. Reminders and the clock don't use the LLM and should answer in 2–3 s. |
| Speech is transcribed wrongly | Download the speech models (section 3). For Indian-English names or Tamil/Hindi, see *Tuning*. |
| Reminders never arrive | `docker compose exec mosquitto mosquitto_sub -v -t 'deskbuddy/#'` shows what n8n sends. Check the *Reminders, brief, events* workflow is published and the `tz` in its *Brief config* matches yours. |
| Wrong reminder time | Check the timezone: `TZ` and `GENERIC_TIMEZONE` in `server/docker-compose.yml`, and `tz` in both config nodes (all `Asia/Kolkata` by default). |
| Brown-outs or resets when it speaks | Power path in section 2: the amp must run from the battery rail, with the 1000 µF capacitor at the 3V3 pin. |
| Garbled characters on the OLED | The firmware maps common Unicode punctuation to ASCII; anything else is dropped. Report the text in an issue. |

## 8. Hardening (if you ever expose it beyond your LAN)

- Put n8n behind HTTPS (Caddy or Cloudflare Tunnel), remove `N8N_SECURE_COOKIE=false`, and pin the certificate in `net.cpp` instead of `setInsecure()`.
- Give Mosquitto a password file (`mosquitto_passwd`), set `allow_anonymous false`, and fill `MQTT_USER`/`MQTT_PASS`.
- Never port-forward 1883 or 5678.

## 9. Ideas for later

- **Traffic updates**: "how long to the office?" with travel time and delays between two places.
- **On-device wake word** with a microWakeWord "hey buddy" model, so no audio leaves the device at all.
- **Google Calendar**: add a Google Calendar node before *Understand* and include today's events in the prompt.
- **Telegram**: a Telegram Trigger that writes into the same `reminders` table, so you can add reminders from your phone.

## Project layout

```
firmware/            ESP32-S3 firmware (PlatformIO)
  include/           config.h (pins, options), secrets.example.h (copy to secrets.h)
  src/               main.cpp, audio.cpp (I2S mic, VAD, speaker), face.cpp (OLED), net.cpp (Wi-Fi, HTTP, MQTT)
  sim/               desktop simulator and tests that run the real firmware code
server/              Docker stack
  docker-compose.yml n8n, Postgres, Mosquitto, Speaches, wakeword, optional Ollama
  setup-n8n.sh       creates credentials, imports and publishes the workflows
  workflows/         the three n8n workflows; src/ holds their code nodes
  wakeword/          openWakeWord UDP service
  init/              database schema
  tests/             end-to-end and rule tests
docs/images/         screens captured from the simulator
```

## License

[MIT](LICENSE) © 2026 Muthusankar. You may use, copy, change and share this project, including commercially, as long as the copyright notice and license text stay with it. It comes with no warranty.
