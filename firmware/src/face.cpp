#include "face.h"
#include <Wire.h>
#include <U8g2lib.h>
#include <time.h>
#include "config.h"

#if OLED_SH1106
static U8G2_SH1106_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, PIN_OLED_SCL, PIN_OLED_SDA);
#else
static U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, PIN_OLED_SCL, PIN_OLED_SDA);
#endif

// ---------------- shared state (guarded by mtx) ----------------
static SemaphoreHandle_t mtx;
static volatile Mood gMood = Mood::Boot;
static volatile float gLevel = 0;
static char gCaption[200] = "";
static char gAlertTitle[32] = "";
static char gAlertBody[256] = "";
static int gBattery = -1;
static float gTemp = NAN;
static char gWeather[12] = "";
static bool gWifi = false, gMqtt = false, gNight = false;
static uint32_t gMoodSince = 0;

static void lock() { xSemaphoreTake(mtx, portMAX_DELAY); }
static void unlock() { xSemaphoreGive(mtx); }

void face::setMood(Mood m) {
  if (gMood != m) { gMood = m; gMoodSince = millis(); }
}
Mood face::mood() { return gMood; }
void face::setLevel(float l) { gLevel = constrain(l, 0.0f, 1.0f); }

// Text arrives as UTF-8, but the fonts hold Latin-1 only. Turn the punctuation
// LLMs like to use (curly quotes, long dashes, ellipsis) into plain ASCII, keep
// Latin-1 letters (stored as one byte, so one byte is always one glyph), and
// drop what cannot be drawn (emoji, other scripts).
static void cleanText(char* dst, size_t cap, const char* src) {
  size_t o = 0;
  const uint8_t* s = (const uint8_t*)(src ? src : "");
  while (*s && o + 3 < cap) {
    if (*s < 0x80) { dst[o++] = (char)*s++; continue; }
    uint32_t cp;
    int n;
    if ((*s & 0xE0) == 0xC0) { cp = *s & 0x1F; n = 1; }
    else if ((*s & 0xF0) == 0xE0) { cp = *s & 0x0F; n = 2; }
    else if ((*s & 0xF8) == 0xF0) { cp = *s & 0x07; n = 3; }
    else { s++; continue; }   // stray byte
    s++;
    while (n-- > 0 && (*s & 0xC0) == 0x80) cp = (cp << 6) | (*s++ & 0x3F);
    if (cp == 0x2018 || cp == 0x2019) dst[o++] = '\'';
    else if (cp == 0x201C || cp == 0x201D) dst[o++] = '"';
    else if (cp == 0x2013 || cp == 0x2014) dst[o++] = '-';
    else if (cp == 0x2026) { dst[o++] = '.'; dst[o++] = '.'; dst[o++] = '.'; }
    else if (cp == 0x00A0) dst[o++] = ' ';
    else if (cp >= 0xA1 && cp <= 0xFF) dst[o++] = (char)cp;
  }
  dst[o] = 0;
}

void face::setCaption(const char* t) {
  lock(); cleanText(gCaption, sizeof(gCaption), t); unlock();
}
void face::setAlert(const char* title, const char* body) {
  lock();
  cleanText(gAlertTitle, sizeof(gAlertTitle), title ? title : "Reminder");
  cleanText(gAlertBody, sizeof(gAlertBody), body);
  unlock();
}
void face::setStatus(int bat, float t, const char* w, bool wifi, bool mqtt) {
  lock();
  gBattery = bat; gTemp = t; gWifi = wifi; gMqtt = mqtt;
  strlcpy(gWeather, w ? w : "", sizeof(gWeather));
  unlock();
}
void face::setNight(bool n) { gNight = n; }

// ---------------- drawing helpers ----------------
static void rbox(int x, int y, int w, int h, int r) {
  if (w < 1 || h < 1) return;
  r = min(r, min(w, h) / 2 - 1);
  if (r < 1) oled.drawBox(x, y, w, h);
  else oled.drawRBox(x, y, w, h, r);
}

// Pill centred on (cx, cy)
static void pill(int cx, int cy, int w, int h) {
  h = max(h, w);  // never thinner than a circle
  rbox(cx - w / 2, cy - h / 2, w, h, w / 2);
}

static void drawStatusBar() {
  char clock[8] = "--:--";
  struct tm tm;
  if (getLocalTime(&tm, 0)) strftime(clock, sizeof(clock), "%H:%M", &tm);

  lock();
  int bat = gBattery; float t = gTemp; bool wifi = gWifi, mqtt = gMqtt;
  char w[12]; strlcpy(w, gWeather, sizeof(w));
  unlock();

  oled.setFont(u8g2_font_5x8_tf);
  oled.drawStr(0, 63, clock);

  if (!isnan(t)) {
    char buf[20];
    snprintf(buf, sizeof(buf), "%d\xb0" "C %s", (int)roundf(t), w);
    int bw = oled.getStrWidth(buf);
    oled.drawStr(64 - bw / 2, 63, buf);
  }

  // connectivity dot: filled = wifi+mqtt, hollow = wifi only, none = offline
  if (wifi && mqtt) oled.drawDisc(100, 59, 2);
  else if (wifi) oled.drawCircle(100, 59, 2);

  // battery icon
  if (bat >= 0) {
    oled.drawFrame(107, 56, 18, 8);
    oled.drawBox(125, 58, 2, 4);
    int fill = map(constrain(bat, 0, 100), 0, 100, 0, 14);
    if (fill > 0) oled.drawBox(109, 58, fill, 4);
  }
}

// Robot eyes. open: 0..1, look: -1..1 horizontal glance
static void drawEyes(float open, float lookX, float lookY, bool happy, bool dead) {
  const int ew = 26, eh = 26, cy = 24;
  const int cx[2] = {40, 88};
  for (int i = 0; i < 2; i++) {
    int x = cx[i] + (int)(lookX * 6);
    int y = cy + (int)(lookY * 4);
    if (dead) {
      oled.drawLine(x - 8, y - 8, x + 8, y + 8);
      oled.drawLine(x - 8, y + 8, x + 8, y - 8);
      oled.drawLine(x - 7, y - 8, x + 9, y + 8);
      oled.drawLine(x - 7, y + 8, x + 9, y - 8);
    } else if (happy) {
      // ^ shape: thick arc made of two lines
      for (int d = 0; d < 3; d++) {
        oled.drawLine(x - 11, y + 4 + d, x, y - 7 + d);
        oled.drawLine(x, y - 7 + d, x + 11, y + 4 + d);
      }
    } else {
      int h = max(2, (int)(eh * open));
      rbox(x - ew / 2, y - h / 2, ew, h, 7);
    }
  }
}

// ChatGPT-voice style row of 4 dots
static void drawDots(Mood m, float lvl, uint32_t t) {
  const int n = 4, w = 14, gap = 22, cy = 26;
  const int x0 = 64 - (gap * (n - 1)) / 2;
  float ts = t / 1000.0f;
  for (int i = 0; i < n; i++) {
    int cx = x0 + i * gap;
    if (m == Mood::Thinking) {
      int dy = (int)(sinf(ts * 7.0f - i * 0.9f) * 7);
      pill(cx, cy + dy, w - 2, w - 2);
    } else {
      // listening / speaking: height follows level with a per-dot wobble
      float wob = 0.55f + 0.45f * sinf(ts * (9.0f + i * 1.7f) + i * 1.3f);
      float centreBias = (i == 1 || i == 2) ? 1.0f : 0.7f;
      int h = w + (int)(lvl * 34.0f * wob * centreBias);
      // idle breathing when there is no sound yet
      if (lvl < 0.03f) h = w + (int)(2 + 2 * sinf(ts * 3.0f + i));
      pill(cx, cy, w, min(h, 48));
    }
  }
}

static void drawCaption(uint32_t sinceMs) {
  char cap[200];
  lock(); strlcpy(cap, gCaption, sizeof(cap)); unlock();
  if (!cap[0]) return;
  oled.setFont(u8g2_font_6x10_tf);
  int wpx = oled.getStrWidth(cap);
  if (wpx <= 128) {
    oled.drawStr(64 - wpx / 2, 62, cap);
  } else {
    // marquee: 30 px/s, pause 1 s at the start
    int offs = (int)((max<int32_t>(0, (int32_t)sinceMs - 1000)) * 30 / 1000) % (wpx + 40);
    oled.drawStr(4 - offs, 62, cap);
    oled.drawStr(4 - offs + wpx + 40, 62, cap);
  }
}

// Reminder card: title bar, then the text wrapped to 21 characters a line.
// Long text (the morning brief) is shown three lines at a time, a new page every 3.5 s.
static void drawAlert(uint32_t t, uint32_t sinceMs) {
  char title[32];
  static char body[256];   // only the render task uses this
  lock(); strlcpy(title, gAlertTitle, sizeof(title)); strlcpy(body, gAlertBody, sizeof(body)); unlock();

  oled.drawBox(0, 0, 128, 13);
  oled.setDrawColor(0);
  oled.setFont(u8g2_font_6x10_tf);
  oled.drawStr(4, 10, title);
  // little bell that wiggles
  int bx = 118 + ((t / 150) % 2 ? 1 : -1);
  oled.drawDisc(bx, 6, 3);
  oled.drawBox(bx - 4, 6, 9, 3);
  oled.setDrawColor(1);

  const int maxChars = 21, perPage = 3, maxLines = 12;
  static char lines[maxLines][maxChars + 1];   // only the render task uses this
  int count = 0, len = strlen(body), i = 0;
  while (i < len && count < maxLines) {
    int end = min(i + maxChars, len);
    if (end < len) {               // break at last space
      int sp = end;
      while (sp > i && body[sp] != ' ') sp--;
      if (sp > i) end = sp;
    }
    int n = end - i;
    memcpy(lines[count], body + i, n); lines[count][n] = 0;
    count++;
    i = end;
    while (i < len && body[i] == ' ') i++;
  }
  int pages = max(1, (count + perPage - 1) / perPage);
  int page = (int)((sinceMs / 3500) % pages);
  for (int l = 0; l < perPage && page * perPage + l < count; l++)
    oled.drawStr(0, 25 + l * 11, lines[page * perPage + l]);

  oled.setFont(u8g2_font_5x8_tf);
  if (pages > 1) {
    char pg[8];
    snprintf(pg, sizeof(pg), "%d/%d", page + 1, pages);
    oled.drawStr(0, 63, pg);
  }
  if ((t / 600) % 2) oled.drawStr(76, 63, "tap = done");
}

// "Hey Alice!" water-break attention screen: flashing frame, bouncing
// headline, a glass that fills while a drop falls into it.
static void drawWater(uint32_t t) {
  // flashing double border
  if ((t / 350) % 2) { oled.drawFrame(0, 0, 128, 64); oled.drawFrame(1, 1, 126, 62); }

  // bouncing headline
  oled.setFont(u8g2_font_helvB12_tf);
  const char* head = "Hey " USER_NAME "!";
  int hw = oled.getStrWidth(head);
  int bounce = (int)roundf(sinf(t / 1000.0f * 9.0f) * 2.0f);
  oled.drawStr(64 - hw / 2, 17 + bounce, head);

  // glass (trapezoid) at the left
  const int gx0 = 10, gx1 = 32, gTop = 24, gBot = 58;
  oled.drawLine(gx0, gTop, gx0 + 3, gBot);
  oled.drawLine(gx1, gTop, gx1 - 3, gBot);
  oled.drawLine(gx0 + 3, gBot, gx1 - 3, gBot);

  // water level rises over 2.4 s, then the glass "refills" from empty
  const int maxFill = gBot - gTop - 4;
  int fill = (int)((t % 2400) * maxFill / 2400);
  int surface = gBot - 1 - fill;
  for (int y = gBot - 1; y > surface; y--) {
    int inset = (y - gTop) * 3 / (gBot - gTop);
    int l = gx0 + inset + 2, r = gx1 - inset - 2;
    // little wave on the top row
    if (y == surface + 1) {
      for (int x = l; x <= r; x++)
        if (((x + (int)(t / 120)) % 4) < 2) oled.drawPixel(x, y);
    } else {
      oled.drawHLine(l, y, r - l + 1);
    }
  }

  // drop falling into the glass
  int dropX = (gx0 + gx1) / 2;
  int dropY = 21 + (int)((t % 600) * (surface - 21) / 600);
  if (dropY < surface - 3) {
    oled.drawDisc(dropX, dropY, 2);
    oled.drawTriangle(dropX - 2, dropY, dropX + 2, dropY, dropX, dropY - 5);
  }

  // message
  oled.setFont(u8g2_font_6x10_tf);
  oled.drawStr(42, 36, "Time for");
  oled.drawStr(42, 48, "water break");
  if ((t / 600) % 2) {
    oled.setFont(u8g2_font_5x8_tf);
    oled.drawStr(68, 60, "tap = done");
  }
}

// ---------------- render task ----------------
static void renderTask(void*) {
  float shownLevel = 0;
  uint32_t nextBlink = millis() + 2500, blinkStart = 0;
  uint32_t nextLook = millis() + 1800;
  float lookX = 0, lookY = 0, targetX = 0, targetY = 0;
  bool dimmed = false;

  for (;;) {
    uint32_t now = millis();
    Mood m = gMood;
    uint32_t since = now - gMoodSince;

    // smooth the audio level (fast attack, slow release)
    float target = gLevel;
    shownLevel += (target - shownLevel) * (target > shownLevel ? 0.6f : 0.15f);

    bool wantDim = gNight && (m == Mood::Idle || m == Mood::Sleep);  // alerts always full brightness
    if (wantDim != dimmed) { oled.setContrast(wantDim ? 1 : 200); dimmed = wantDim; }

    oled.clearBuffer();
    switch (m) {
      case Mood::Boot: {
        oled.setFont(u8g2_font_helvB12_tf);
        const char* name = "DeskBuddy";
        oled.drawStr(64 - oled.getStrWidth(name) / 2, 26, name);
        drawCaption(since);
        break;
      }
      case Mood::Idle:
      case Mood::Sleep: {
        if (gNight || m == Mood::Sleep) {
          drawEyes(0.08f, 0, 0.3f, false, false);
          oled.setFont(u8g2_font_6x10_tf);
          if ((now / 700) % 3 > 0) oled.drawStr(104, 10, "z");
          if ((now / 700) % 3 > 1) oled.drawStr(112, 4 + 6, "Z");
        } else {
          // blink
          if (now > nextBlink) { blinkStart = now; nextBlink = now + 2500 + random(4000); }
          float open = 1.0f;
          uint32_t b = now - blinkStart;
          if (b < 160) open = fabsf(1.0f - b / 80.0f);  // close then open
          // glance around
          if (now > nextLook) {
            targetX = (random(3) - 1) * 0.8f;
            targetY = (random(3) - 1) * 0.4f;
            nextLook = now + 1500 + random(3500);
          }
          lookX += (targetX - lookX) * 0.2f;
          lookY += (targetY - lookY) * 0.2f;
          drawEyes(max(open, 0.08f), lookX, lookY, false, false);
        }
        drawStatusBar();
        break;
      }
      case Mood::Listening:
      case Mood::Speaking:
      case Mood::Thinking:
        drawDots(m, shownLevel, now);
        if (m == Mood::Listening) {
          oled.setFont(u8g2_font_5x8_tf);
          oled.drawStr(43, 63, "listening");
        } else if (m == Mood::Thinking) {
          oled.setFont(u8g2_font_5x8_tf);
          oled.drawStr(46, 63, "thinking");
        } else {
          drawCaption(since);
        }
        break;
      case Mood::Happy:
        drawEyes(1, 0, 0, true, false);
        break;
      case Mood::Alert:
        drawAlert(now, since);
        break;
      case Mood::Water:
        drawWater(now);
        break;
      case Mood::Error:
        drawEyes(1, 0, 0, false, true);
        drawCaption(since);
        break;
    }
    oled.sendBuffer();
    vTaskDelay(pdMS_TO_TICKS(33));  // ~30 fps (I2C @400 kHz takes ~25 ms/frame)
  }
}

void face::begin() {
  mtx = xSemaphoreCreateMutex();
  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  oled.setBusClock(400000);
  oled.begin();
  oled.enableUTF8Print();
  gMoodSince = millis();
  // core 0: Wi-Fi also lives there, but rendering is light; main loop keeps core 1
  xTaskCreatePinnedToCore(renderTask, "face", 6144, nullptr, 1, nullptr, 0);
}
