#pragma once
// Simulator stand-in for U8g2lib.h. It wraps the real U8g2 C library (same
// drawing code and fonts as on the device) and hands every finished frame to
// the simulator instead of an I2C display.
#include <Arduino.h>
#include "u8g2.h"   // the real library: .pio/libdeps/deskbuddy/U8g2/src/clib
#ifndef U8X8_PIN_NONE
#define U8X8_PIN_NONE 255
#endif

namespace sim { void onFrame(const uint8_t* buf, int tileW, int tileH); void onContrast(int c); }

class U8G2 {
 public:
  u8g2_t u;
  void setBusClock(uint32_t) {}
  void begin() { u8g2_InitDisplay(&u); u8g2_ClearDisplay(&u); u8g2_SetPowerSave(&u, 0); }
  void enableUTF8Print() {}
  void setContrast(uint8_t c) { u8g2_SetContrast(&u, c); sim::onContrast(c); }
  void clearBuffer() { u8g2_ClearBuffer(&u); }
  void sendBuffer() {
    u8g2_SendBuffer(&u);
    sim::onFrame(u8g2_GetBufferPtr(&u), u8g2_GetBufferTileWidth(&u), u8g2_GetBufferTileHeight(&u));
  }
  void setFont(const uint8_t* f) { u8g2_SetFont(&u, f); }
  void setDrawColor(uint8_t c) { u8g2_SetDrawColor(&u, c); }
  int drawStr(int x, int y, const char* s) { return u8g2_DrawStr(&u, x, y, s); }
  int getStrWidth(const char* s) { return u8g2_GetStrWidth(&u, s); }
  void drawBox(int x, int y, int w, int h) { u8g2_DrawBox(&u, x, y, w, h); }
  void drawRBox(int x, int y, int w, int h, int r) { u8g2_DrawRBox(&u, x, y, w, h, r); }
  void drawFrame(int x, int y, int w, int h) { u8g2_DrawFrame(&u, x, y, w, h); }
  void drawDisc(int x, int y, int r) { u8g2_DrawDisc(&u, x, y, r, U8G2_DRAW_ALL); }
  void drawCircle(int x, int y, int r) { u8g2_DrawCircle(&u, x, y, r, U8G2_DRAW_ALL); }
  void drawLine(int x0, int y0, int x1, int y1) { u8g2_DrawLine(&u, x0, y0, x1, y1); }
  void drawHLine(int x, int y, int w) { u8g2_DrawHLine(&u, x, y, w); }
  void drawPixel(int x, int y) { u8g2_DrawPixel(&u, x, y); }
  void drawTriangle(int x0, int y0, int x1, int y1, int x2, int y2) { u8g2_DrawTriangle(&u, x0, y0, x1, y1, x2, y2); }
};

extern "C" uint8_t sim_u8x8_byte(u8x8_t*, uint8_t, uint8_t, void*);
extern "C" uint8_t sim_u8x8_gpio(u8x8_t*, uint8_t, uint8_t, void*);

class U8G2_SSD1306_128X64_NONAME_F_HW_I2C : public U8G2 {
 public:
  U8G2_SSD1306_128X64_NONAME_F_HW_I2C(const u8g2_cb_t* rot, uint8_t = 255, uint8_t = 255, uint8_t = 255) {
    u8g2_Setup_ssd1306_i2c_128x64_noname_f(&u, rot, sim_u8x8_byte, sim_u8x8_gpio);
  }
};

class U8G2_SH1106_128X64_NONAME_F_HW_I2C : public U8G2 {
 public:
  U8G2_SH1106_128X64_NONAME_F_HW_I2C(const u8g2_cb_t* rot, uint8_t = 255, uint8_t = 255, uint8_t = 255) {
    u8g2_Setup_sh1106_i2c_128x64_noname_f(&u, rot, sim_u8x8_byte, sim_u8x8_gpio);
  }
};
