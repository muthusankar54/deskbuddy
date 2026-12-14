#include "audio.h"
#include <driver/i2s.h>
#include "config.h"

// I2S0 = microphone (RX), I2S1 = speaker amp (TX)
#define MIC_PORT I2S_NUM_0
#define SPK_PORT I2S_NUM_1

static uint32_t spkRate = 0;

static void ampEnable(bool on) {
#if PIN_AMP_SD >= 0
  digitalWrite(PIN_AMP_SD, on ? HIGH : LOW);
#endif
}

static bool micInit() {
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX);
  cfg.sample_rate = MIC_SAMPLE_RATE;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT;   // INMP441 sends 24 bits in a 32-bit slot
  cfg.channel_format = MIC_USE_RIGHT ? I2S_CHANNEL_FMT_ONLY_RIGHT : I2S_CHANNEL_FMT_ONLY_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count = 8;
  cfg.dma_buf_len = 512;
  cfg.use_apll = false;

  i2s_pin_config_t pins = {};
  pins.mck_io_num = I2S_PIN_NO_CHANGE;
  pins.bck_io_num = PIN_MIC_SCK;
  pins.ws_io_num = PIN_MIC_WS;
  pins.data_out_num = I2S_PIN_NO_CHANGE;
  pins.data_in_num = PIN_MIC_SD;

  if (i2s_driver_install(MIC_PORT, &cfg, 0, nullptr) != ESP_OK) return false;
  return i2s_set_pin(MIC_PORT, &pins) == ESP_OK;
}

static bool spkInit() {
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  cfg.sample_rate = 24000;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;    // always stereo frames; MAX98357A mixes (L+R)/2
  cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count = 8;
  cfg.dma_buf_len = 512;
  cfg.use_apll = false;
  cfg.tx_desc_auto_clear = true;                       // silence on underrun instead of a buzz

  i2s_pin_config_t pins = {};
  pins.mck_io_num = I2S_PIN_NO_CHANGE;
  pins.bck_io_num = PIN_AMP_BCLK;
  pins.ws_io_num = PIN_AMP_LRC;
  pins.data_out_num = PIN_AMP_DIN;
  pins.data_in_num = I2S_PIN_NO_CHANGE;

  if (i2s_driver_install(SPK_PORT, &cfg, 0, nullptr) != ESP_OK) return false;
  if (i2s_set_pin(SPK_PORT, &pins) != ESP_OK) return false;
  spkRate = 24000;
  return true;
}

bool audio::begin() {
#if PIN_AMP_SD >= 0
  pinMode(PIN_AMP_SD, OUTPUT);
#endif
  ampEnable(false);
  bool ok = micInit() && spkInit();
  if (!ok) Serial.println("[audio] I2S init failed");
  return ok;
}

// ---------------------------------------------------------------- record
static void writeWavHeader(uint8_t* h, uint32_t dataBytes, uint32_t rate) {
  auto w32 = [&](int o, uint32_t v) { h[o] = v; h[o + 1] = v >> 8; h[o + 2] = v >> 16; h[o + 3] = v >> 24; };
  auto w16 = [&](int o, uint16_t v) { h[o] = v; h[o + 1] = v >> 8; };
  memcpy(h, "RIFF", 4);      w32(4, 36 + dataBytes);
  memcpy(h + 8, "WAVEfmt ", 8); w32(16, 16);
  w16(20, 1);                // PCM
  w16(22, 1);                // mono
  w32(24, rate);
  w32(28, rate * 2);         // byte rate
  w16(32, 2);                // block align
  w16(34, 16);               // bits
  memcpy(h + 36, "data", 4); w32(40, dataBytes);
}

static float micDc = 0;

size_t audio::readMic(int16_t* out, size_t n, float& rms) {
  static int32_t raw[512];
  if (n > 512) n = 512;
  size_t got = 0;
  rms = 0;
  if (i2s_read(MIC_PORT, raw, n * 4, &got, pdMS_TO_TICKS(200)) != ESP_OK) return 0;
  size_t cnt = got / 4;
  double sumSq = 0;
  for (size_t i = 0; i < cnt; i++) {
    float s = (float)(raw[i] >> MIC_SHIFT);
    micDc += (s - micDc) * 0.002f;             // remove DC offset
    s -= micDc;
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    out[i] = (int16_t)s;
    sumSq += (double)s * s;
  }
  if (cnt) rms = (float)sqrt(sumSq / cnt) / 32768.0f;
  return cnt;
}

void audio::flushMic() {
  static int16_t junk[512];
  float r;
  i2s_zero_dma_buffer(MIC_PORT);
  for (int i = 0; i < 2; i++) readMic(junk, 512, r);  // ~64 ms: button click / mic settle
}

static uint8_t* allocWav(size_t maxSamples) {
  uint8_t* buf = (uint8_t*)ps_malloc(44 + maxSamples * 2);
  if (!buf) Serial.println("[audio] no PSRAM for recording");
  return buf;
}

static float levelFromRms(float rms) { return min(1.0f, rms * 6.0f); }  // speech RMS ~0.02-0.15

uint8_t* audio::recordWav(HoldFn hold, LevelFn onLevel, size_t& outLen, uint32_t& outMs) {
  const size_t maxSamples = (size_t)MIC_SAMPLE_RATE * MAX_RECORD_SECONDS;
  uint8_t* buf = allocWav(maxSamples);
  if (!buf) return nullptr;
  int16_t* pcm = (int16_t*)(buf + 44);

  flushMic();
  size_t n = 0;
  uint32_t t0 = millis();
  while (n < maxSamples && hold()) {
    float rms;
    size_t k = readMic(pcm + n, min((size_t)512, maxSamples - n), rms);
    if (!k) break;
    n += k;
    if (onLevel) onLevel(levelFromRms(rms));
  }
  if (onLevel) onLevel(0);
  outMs = millis() - t0;
  writeWavHeader(buf, n * 2, MIC_SAMPLE_RATE);
  outLen = 44 + n * 2;
  return buf;
}

uint8_t* audio::recordCommand(const int16_t* preroll, size_t prerollLen, float noiseRms,
                              LevelFn onLevel, size_t& outLen, bool& heardSpeech) {
  const size_t maxSamples = (size_t)MIC_SAMPLE_RATE * MAX_RECORD_SECONDS;
  uint8_t* buf = allocWav(maxSamples);
  if (!buf) return nullptr;
  int16_t* pcm = (int16_t*)(buf + 44);

  size_t n = min(prerollLen, maxSamples / 4);
  if (preroll && n) memcpy(pcm, preroll + (prerollLen - n), n * 2);

  const float threshold = max(VAD_MIN_RMS, noiseRms * VAD_NOISE_FACTOR);
  bool speech = false;
  uint32_t silentMs = 0, elapsedMs = 0;
  while (n < maxSamples) {
    float rms;
    size_t k = readMic(pcm + n, min((size_t)512, maxSamples - n), rms);
    if (!k) break;
    n += k;
    uint32_t frameMs = k * 1000 / MIC_SAMPLE_RATE;
    elapsedMs += frameMs;
    if (onLevel) onLevel(levelFromRms(rms));
    // The first frames hold the "listening" blip as the mic heard it: that is not you talking.
    if (elapsedMs > VAD_BLIP_GUARD_MS) {
      if (rms > threshold) { speech = true; silentMs = 0; }
      else if (speech) silentMs += frameMs;
    }
    if (speech && silentMs >= VAD_SILENCE_MS) break;          // you finished talking
    if (!speech && elapsedMs >= VAD_NO_SPEECH_MS) break;      // you said nothing
  }
  if (onLevel) onLevel(0);
  heardSpeech = speech;
  writeWavHeader(buf, n * 2, MIC_SAMPLE_RATE);
  outLen = 44 + n * 2;
  return buf;
}

// ---------------------------------------------------------------- play
static void setRate(uint32_t rate) {
  if (rate != spkRate) {
    i2s_set_clk(SPK_PORT, rate, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_STEREO);
    spkRate = rate;
  }
}

// Plays interleaved 16-bit frames with `channels` channels.
static void playFrames(const int16_t* src, size_t frames, int channels, uint32_t rate, LevelFn onLevel) {
  setRate(rate);
  ampEnable(true);
  delay(5);
  static int16_t out[512];  // 256 stereo frames
  const float vol = SPEAKER_VOLUME;
  size_t i = 0, written;
  while (i < frames) {
    size_t chunk = min((size_t)256, frames - i);
    double sumSq = 0;
    for (size_t k = 0; k < chunk; k++) {
      int32_t l, r;
      if (channels == 2) { l = src[(i + k) * 2]; r = src[(i + k) * 2 + 1]; }
      else { l = r = src[i + k]; }
      l = (int32_t)(l * vol); r = (int32_t)(r * vol);
      out[k * 2] = (int16_t)l;
      out[k * 2 + 1] = (int16_t)r;
      sumSq += (double)l * l;
    }
    i2s_write(SPK_PORT, out, chunk * 4, &written, portMAX_DELAY);
    if (onLevel) onLevel(min(1.0f, (float)sqrt(sumSq / chunk) / 32768.0f * 5.0f));
    i += chunk;
  }
  // push silence so the tail is not cut, then mute the amp
  memset(out, 0, sizeof(out));
  for (int k = 0; k < 6; k++) i2s_write(SPK_PORT, out, sizeof(out), &written, portMAX_DELAY);
  if (onLevel) onLevel(0);
  ampEnable(false);
}

static uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t* p) { return p[0] | (p[1] << 8); }

bool audio::playWav(const uint8_t* wav, size_t len, LevelFn onLevel) {
  if (!wav || len < 44 || memcmp(wav, "RIFF", 4) || memcmp(wav + 8, "WAVE", 4)) {
    Serial.println("[audio] not a WAV file");
    return false;
  }
  uint16_t fmt = 0, channels = 1, bits = 16;
  uint32_t rate = 24000;
  const uint8_t* data = nullptr;
  uint32_t dataLen = 0;

  size_t p = 12;
  while (p + 8 <= len) {
    uint32_t sz = rd32(wav + p + 4);
    if (!memcmp(wav + p, "fmt ", 4) && p + 24 <= len) {
      fmt = rd16(wav + p + 8);
      channels = rd16(wav + p + 10);
      rate = rd32(wav + p + 12);
      bits = rd16(wav + p + 22);
    } else if (!memcmp(wav + p, "data", 4)) {
      data = wav + p + 8;
      // streamed WAVs often carry 0 / 0xFFFFFFFF as the size: use what we actually have
      dataLen = (sz == 0 || sz > len - (p + 8)) ? len - (p + 8) : sz;
      break;
    }
    p += 8 + sz + (sz & 1);
  }
  if (!data || fmt != 1 || bits != 16 || channels < 1 || channels > 2) {
    Serial.printf("[audio] unsupported WAV fmt=%u bits=%u ch=%u\n", fmt, bits, channels);
    return false;
  }
  playFrames((const int16_t*)data, dataLen / (2 * channels), channels, rate, onLevel);
  return true;
}

static void tone(int16_t* buf, size_t frames, float freq, uint32_t rate, float amp) {
  for (size_t i = 0; i < frames; i++) {
    float env = min(1.0f, min(i, frames - i) / (rate * 0.01f));   // 10 ms fade in/out
    buf[i] = (int16_t)(sinf(2 * PI * freq * i / rate) * amp * env * 32767);
  }
}

void audio::chime() {
  const uint32_t rate = 24000;
  const size_t n = rate / 7;
  int16_t* b = (int16_t*)ps_malloc(n * 2 * 2);
  if (!b) return;
  tone(b, n, 880, rate, 0.5f);
  tone(b + n, n, 1318.5f, rate, 0.5f);
  playFrames(b, n * 2, 1, rate, nullptr);
  free(b);
}

void audio::blip() {
  const uint32_t rate = 24000;
  const size_t n = rate / 16;   // ~60 ms
  int16_t* b = (int16_t*)ps_malloc(n * 2);
  if (!b) return;
  tone(b, n, 1567.98f, rate, 0.35f);
  playFrames(b, n, 1, rate, nullptr);
  free(b);
}

void audio::errorTone() {
  const uint32_t rate = 24000;
  const size_t n = rate / 4;
  int16_t* b = (int16_t*)ps_malloc(n * 2);
  if (!b) return;
  tone(b, n, 220, rate, 0.4f);
  playFrames(b, n, 1, rate, nullptr);
  free(b);
}
