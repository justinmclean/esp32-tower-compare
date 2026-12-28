// SPDX-License-Identifier: GPL-3.0-or-later
// Draws the page into the top 320x200, leaving the bottom 40 rows for the app's buttons.
// Works on M5.Display or, to avoid flicker, an M5Canvas.
#pragma once
#include <M5GFX.h>
#include <stdio.h>
#include "phones.h"

inline void drawPhones(lgfx::LGFXBase &g, const PhoneActivity &p, uint32_t now) {
  static const uint32_t COLOUR[PHONE_CARRIERS] = {0x4DA3FFu, 0xFFC533u, 0xFF6464u};
  static const char *const LEVEL[] = {"learning", "quiet", "some", "busy"};
  const uint32_t back = 0x050A1Eu, dim = 0x8C9BB4u, track = 0x1C2742u;
  char s[64];
  g.fillRect(0, 0, 320, 200, back);
  g.setTextSize(1);
  g.setFont(&fonts::FreeSansBold9pt7b);
  g.setTextColor(0xFFFFFFu, back);
  g.setTextDatum(textdatum_t::top_left);
  g.drawString("Phones nearby", 8, 5);
  g.setFont(&fonts::Font2);
  g.setTextColor(dim, back);
  g.setTextDatum(textdatum_t::top_right);
  snprintf(s, sizeof s, "%s  %d MHz", phoneCityName(p.city()), p.tuneMhz());
  g.drawString(s, 312, 6);

  for (int c = 0; c < PHONE_CARRIERS; c++) {
    const PhoneStatus t = p.status(c);
    const int y = 27 + 51 * c;
    g.setFont(&fonts::Font2);
    g.setTextDatum(textdatum_t::top_left);
    g.setTextColor(COLOUR[c], back);
    g.drawString(phoneCarrierName(c), 8, y);
    g.setTextColor(0xFFFFFFu, back);
    g.drawString(LEVEL[t.level], 78, y);
    g.setTextDatum(textdatum_t::top_right);
    g.setTextColor(dim, back);
    if (t.level != PHONE_LEARNING && t.mhz) {
      const unsigned ago = (now - t.heardMs) / 1000;
      if (ago < 100) snprintf(s, sizeof s, "%d MHz  +%.0f dB  %us ago", t.mhz, t.strength, ago);
      else snprintf(s, sizeof s, "%d MHz  +%.0f dB  %um ago", t.mhz, t.strength, ago / 60);
      g.drawString(s, 312, y);
    }
    g.fillRect(8, y + 17, 304, 8, track);
    int w = (int)(304 * t.busy + 0.5f);
    if (t.level == PHONE_LEARNING) w = 0;
    if (w > 0) g.fillRect(8, y + 17, w > 304 ? 304 : w, 8, COLOUR[c]);
    for (int i = 0; i < 118; i++) {  // newest on the right
      const int h = (p.history(c, i) * 18 + 254) / 255;
      if (h) g.fillRect(310 - 2 * i, y + 46 - h, 2, h, COLOUR[c]);
    }
    g.drawFastHLine(76, y + 46, 236, track);
    g.setTextDatum(textdatum_t::top_left);
    if (t.atLeast) {
      g.setTextColor(0xFFFFFFu, back);
      snprintf(s, sizeof s, t.atLeast == 1 ? "%d+ phone" : "%d+ phones", t.atLeast);
      g.drawString(s, 8, y + 30);
    }
  }
  g.setFont(&fonts::Font2);
  g.setTextDatum(textdatum_t::top_left);
  const bool over = p.overloaded(now);
  g.setTextColor(over ? 0xFF9632u : dim, back);
  g.drawString(over ? "Very strong signal: others may be ghosts" : "Fewest sending at once, not a total", 8, 182);
}
