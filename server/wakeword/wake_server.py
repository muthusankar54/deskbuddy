"""DeskBuddy wake-word service.

The ESP32 streams 16 kHz / 16-bit mono PCM over UDP while it is idle.
This service runs openWakeWord on that stream and, when the wake phrase is
heard, publishes {"score": ...} to MQTT topic deskbuddy/wake. Audio is
processed in memory and discarded - nothing is recorded or stored.
"""
import json
import logging
import os
import socket
import time

import numpy as np
import paho.mqtt.client as mqtt
from openwakeword.model import Model

MODEL = os.getenv("WAKE_MODEL", "hey_jarvis")          # name of a pretrained model, or /models/hey_buddy.onnx
THRESHOLD = float(os.getenv("WAKE_THRESHOLD", "0.5"))
COOLDOWN_S = float(os.getenv("WAKE_COOLDOWN_S", "2.0"))
UDP_PORT = int(os.getenv("UDP_PORT", "7777"))
MQTT_HOST = os.getenv("MQTT_HOST", "mosquitto")
MQTT_PORT = int(os.getenv("MQTT_PORT", "1883"))
MQTT_USER = os.getenv("MQTT_USER", "")
MQTT_PASS = os.getenv("MQTT_PASS", "")
TOPIC = os.getenv("WAKE_TOPIC", "deskbuddy/wake")
CHUNK = 1280                                            # 80 ms at 16 kHz - what openWakeWord expects
IDLE_RESET_S = 1.0                                      # stream gap -> reset model state

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("wake")


def make_mqtt() -> mqtt.Client:
    try:
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="deskbuddy-wake")
    except AttributeError:  # paho-mqtt < 2.0
        client = mqtt.Client(client_id="deskbuddy-wake")
    if MQTT_USER:
        client.username_pw_set(MQTT_USER, MQTT_PASS)
    client.reconnect_delay_set(1, 30)
    client.connect_async(MQTT_HOST, MQTT_PORT, keepalive=30)
    client.loop_start()
    return client


class Detector:
    """Feeds 80 ms chunks to openWakeWord; returns a score when the phrase is detected."""

    def __init__(self, model: Model, threshold: float, cooldown_s: float):
        self.model = model
        self.threshold = threshold
        self.cooldown_s = cooldown_s
        self.buf = np.zeros(0, dtype=np.int16)
        self.last_fire = 0.0
        self.last_audio = 0.0

    def feed(self, pcm: bytes, now: float):
        if now - self.last_audio > IDLE_RESET_S:
            # device was busy (talking / thinking): start fresh so old audio can't trigger
            self.buf = np.zeros(0, dtype=np.int16)
            self.model.reset()
        self.last_audio = now
        if len(pcm) % 2:
            pcm = pcm[:-1]
        self.buf = np.concatenate([self.buf, np.frombuffer(pcm, dtype="<i2")])
        hit = None
        while len(self.buf) >= CHUNK:
            frame, self.buf = self.buf[:CHUNK], self.buf[CHUNK:]
            scores = self.model.predict(frame)
            score = float(max(scores.values())) if scores else 0.0
            if score >= self.threshold and now - self.last_fire >= self.cooldown_s:
                self.last_fire = now
                self.model.reset()
                hit = score
        return hit


def main():
    framework = "tflite" if MODEL.endswith(".tflite") else "onnx"
    model = Model(wakeword_models=[MODEL], inference_framework=framework)
    log.info("loaded wake model %s (%s), threshold %.2f", MODEL, framework, THRESHOLD)
    detector = Detector(model, THRESHOLD, COOLDOWN_S)
    client = make_mqtt()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", UDP_PORT))
    log.info("listening for audio on udp/%d", UDP_PORT)

    while True:
        data, addr = sock.recvfrom(4096)
        score = detector.feed(data, time.monotonic())
        if score is not None:
            log.info("wake word from %s (score %.2f)", addr[0], score)
            client.publish(TOPIC, json.dumps({"score": round(score, 3)}), qos=0)


if __name__ == "__main__":
    main()
