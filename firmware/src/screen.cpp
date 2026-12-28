#include "screen.h"
#include "phones_page.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <utility>

static const int TOP_H = 24, BUTTON_Y = 206, BUTTON_W = SCREEN_W / BUTTONS, CARD_H = 60;
static const float FULL_DB = 40;              // the strength that fills a bar

static uint16_t colourOf(Carrier c) {
  static const uint8_t rgb[CARRIERS][3] = {{70, 140, 255}, {33, 180, 160}, {235, 70, 70}};
  return lgfx::color565(rgb[c][0], rgb[c][1], rgb[c][2]);
}
static uint16_t dim() { return lgfx::color565(34, 38, 54); }

static void bar(LovyanGFX &g, int x, int y, int w, int h, float share, uint16_t colour) {
  int full = lroundf(std::clamp(share, 0.0f, 1.0f) * w);
  g.fillRect(x + full, y, w - full, h, dim());
  g.fillRect(x, y, full, h, colour);
}

static void drawFrame(LovyanGFX &g, const char *title, const char *right, const char *place, Button lit) {
  g.fillScreen(TFT_BLACK);
  g.fillRect(0, 0, SCREEN_W, TOP_H, TFT_NAVY);
  g.setTextColor(TFT_WHITE, TFT_NAVY);
  g.setFont(&fonts::FreeSansBold9pt7b);
  g.setTextDatum(middle_left);
  g.drawString(title, 6, TOP_H / 2);
  g.setFont(&fonts::Font2);
  g.setTextDatum(middle_right);
  g.drawString(right, SCREEN_W - 6, TOP_H / 2);
  const char *names[BUTTONS] = {"Compare", "Cells", place};
  g.setTextDatum(middle_center);
  for (int b = 0; b < BUTTONS; b++) {
    uint16_t back = b == lit ? lgfx::color565(253, 231, 37) : TFT_NAVY;
    g.fillRoundRect(b * BUTTON_W + 1, BUTTON_Y, BUTTON_W - 2, SCREEN_H - BUTTON_Y, 4, back);
    g.setTextColor(b == lit ? TFT_BLACK : TFT_WHITE, back);
    g.drawString(names[b], b * BUTTON_W + BUTTON_W / 2, (BUTTON_Y + SCREEN_H) / 2);
  }
}

void screenCompare(LovyanGFX &g, const char *place, const BlockView *blocks, int count, int measuring) {
  char s[48];
  if (measuring) snprintf(s, sizeof s, "listening at %d MHz", measuring);
  else snprintf(s, sizeof s, "measuring noise");
  drawFrame(g, "Towers", s, place, COMPARE);
  for (int c = 0; c < CARRIERS; c++) {
    int y = TOP_H + 1 + c * CARD_H;
    float best = -1, used = 0, width = 0;
    for (int i = 0; i < count; i++) {
      const BlockView &b = blocks[i];
      if (b.block->carrier != c || !b.measured) continue;
      best = std::max(best, b.strength);
      if (b.busy < 0) continue;
      used += b.busy * (b.block->to - b.block->from);
      width += b.block->to - b.block->from;
    }
    g.setTextDatum(middle_left);
    g.setFont(&fonts::FreeSansBold9pt7b);
    g.setTextColor(colourOf((Carrier)c), TFT_BLACK);
    g.drawString(CARRIER_NAMES[c], 6, y + 20);
    g.setFont(&fonts::Font2);
    g.setTextColor(TFT_WHITE, TFT_BLACK);
    bar(g, 98, y + 5, 140, 12, best / FULL_DB, colourOf((Carrier)c));
    if (best < 0) snprintf(s, sizeof s, "...");
    else snprintf(s, sizeof s, "%.0f dB", best);
    g.drawString(s, 244, y + 11);
    bar(g, 98, y + 22, 140, 12, width ? used / width : 0, lgfx::color565(253, 231, 37));
    if (best < 0) snprintf(s, sizeof s, "...");
    else if (!width) snprintf(s, sizeof s, "too weak");
    else snprintf(s, sizeof s, "%.0f%% busy", 100 * used / width);
    g.drawString(s, 244, y + 28);

    // Each block: its strength as a little bar, under the band and where it starts.
    int n = std::count_if(blocks, blocks + count, [c](const BlockView &b) { return b.block->carrier == c; });
    int w = (SCREEN_W - 12) / std::max(n, 1), x = 6;
    g.setFont(&fonts::Font0);
    g.setTextDatum(top_left);
    for (int i = 0; i < count; i++) {
      const BlockView &b = blocks[i];
      if (b.block->carrier != c) continue;
      snprintf(s, sizeof s, n > 5 ? "%d" : "B%d %d", n > 5 ? b.block->from : b.block->band, b.block->from);
      g.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
      g.drawString(s, x, y + 40);
      bar(g, x, y + 50, w - 6, 4, b.measured ? b.strength / FULL_DB : 0, colourOf((Carrier)c));
      x += w;
    }
    if (c) g.drawFastHLine(0, y - 1, SCREEN_W, dim());
  }
}

static const int HEAD_Y = TOP_H + 4, LIST_Y = HEAD_Y + 12, ROW = 15, ROWS = (BUTTON_Y - LIST_Y) / ROW;

// The first row shown of a list that doesn't fit, kept between drawings.
static int first;

void screenScrollTop() { first = 0; }

bool screenDrag(bool pressed, bool held, int y) {
  static int lastY = -1;                    // -1: not dragging a list
  if (pressed) {
    lastY = y > TOP_H && y < BUTTON_Y ? y : -1;
    return false;
  }
  if (!held || lastY < 0) {
    lastY = -1;
    return false;
  }
  int rows = (lastY - y) / ROW;             // finger up: further down the list
  if (!rows) return false;
  first = std::max(first + rows, 0);
  lastY -= rows * ROW;
  return true;
}

// Keeps the first row in range for this list, and returns it.
static int firstRow(int count, int rows) {
  first = std::clamp(first, 0, std::max(count - rows, 0));
  return first;
}

// A thin bar at the right edge: how much of the list shows, and where.
static void drawScrollBar(LovyanGFX &g, int top, int rows, int count) {
  if (count <= rows) return;
  const int h = rows * ROW;
  g.fillRect(SCREEN_W - 3, top + h * first / count, 3, std::max(h * rows / count, 4), TFT_DARKGREY);
}

// Green is good, yellow fair, red poor: the steps usually used for a phone's signal to noise.
static void drawQuality(LovyanGFX &g, int y, float quality) {
  uint16_t grade = quality >= 13 ? lgfx::color565(60, 200, 90) : quality >= 0 ? lgfx::color565(253, 231, 37) : lgfx::color565(235, 70, 70);
  bar(g, 276, y - 4, 22, 8, quality / 25, grade);
  char s[8];
  snprintf(s, sizeof s, "%.0f", quality);
  g.drawString(s, 302, y);
}

void screenCells(LovyanGFX &g, const char *place, const CellView *cells, int count, const char *status) {
  char s[32];
  drawFrame(g, "4G cells", status, place, CELLS);
  g.setFont(&fonts::Font0);
  g.setTextDatum(top_left);
  g.setTextColor(TFT_DARKGREY, TFT_BLACK);
  g.drawString("Carrier", 6, HEAD_Y);
  g.drawString("Band  MHz", 70, HEAD_Y);
  g.drawString("Cell", 148, HEAD_Y);
  g.drawString("Width", 178, HEAD_Y);
  g.drawString("Ants", 214, HEAD_Y);
  g.drawString("Power", 242, HEAD_Y);
  g.drawString("Quality", 276, HEAD_Y);
  g.setFont(&fonts::Font2);
  if (!count) {
    g.setTextDatum(middle_center);
    g.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    g.drawString("Listening for towers...", SCREEN_W / 2, (LIST_Y + BUTTON_Y) / 2);
  }
  g.setTextDatum(middle_left);
  const int f = firstRow(count, ROWS);
  drawScrollBar(g, LIST_Y, ROWS, count);
  for (int i = 0; i < std::min(count - f, ROWS); i++) {
    const CellView &c = cells[f + i];
    int y = LIST_Y + i * ROW + ROW / 2;
    g.setTextColor(colourOf(c.carrier), TFT_BLACK);
    g.drawString(CARRIER_NAMES[c.carrier], 6, y);
    g.setTextColor(c.id < 0 || c.age > 60 ? TFT_DARKGREY : TFT_WHITE, TFT_BLACK);
    snprintf(s, sizeof s, "B%d %.1f", c.band, c.mhz);
    g.drawString(s, 70, y);
    snprintf(s, sizeof s, "%.0f", std::max(c.strength, 0.0f));
    g.drawString(s, 246, y);
    if (c.id < 0) {
      g.drawString("...", 148, y);
      continue;
    }
    g.drawNumber(c.id, 148, y);
    drawQuality(g, y, c.quality);
    if (!c.wide) {
      g.drawString("...", 178, y);
      continue;
    }
    snprintf(s, sizeof s, "%g", c.wide);
    g.drawString(s, 178, y);
    g.drawNumber(c.antennas, 222, y);
  }
}

static void drawEmpty(LovyanGFX &g, const char *why) {
  g.setFont(&fonts::Font2);
  g.setTextDatum(middle_center);
  g.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  g.drawString(why, SCREEN_W / 2, (LIST_Y + BUTTON_Y) / 2);
}
static void drawHeads(LovyanGFX &g, std::initializer_list<std::pair<int, const char *>> heads) {
  g.setFont(&fonts::Font0);
  g.setTextDatum(top_left);
  g.setTextColor(TFT_DARKGREY, TFT_BLACK);
  for (auto &h : heads) g.drawString(h.second, h.first, HEAD_Y);
  g.setFont(&fonts::Font2);
  g.setTextDatum(middle_left);
}

Carrier carrierOf(const NetworkInfo &net, int i) {
  if (i >= net.count || net.code[i].country != 505) return CARRIERS;
  switch (net.code[i].network) {
    case 1: return TELSTRA;
    case 2: return OPTUS;
    case 3: return VODAFONE;
    default: return CARRIERS;
  }
}

void screenNetworks(LovyanGFX &g, const char *place, const NetworkView *cells, int count, const char *status) {
  char s[40];
  drawFrame(g, "Networks", status, place, CELLS);
  drawHeads(g, {{6, "Network"}, {128, "MHz"}, {176, "Cell"}, {206, "Area"}, {250, "Tower-sector"}});
  if (!count) drawEmpty(g, "No cells read yet...");
  g.setTextDatum(middle_left);
  const int f = firstRow(count, ROWS);
  drawScrollBar(g, LIST_Y, ROWS, count);
  for (int i = 0; i < std::min(count - f, ROWS); i++) {
    const NetworkView &c = cells[f + i];
    int y = LIST_Y + i * ROW + ROW / 2;
    uint16_t plain = c.age > 60 ? TFT_DARKGREY : TFT_WHITE;
    if (c.net.count) {
      Carrier who = carrierOf(c.net, 0);
      int n = 0;                             // "505-01 Telstra", or every code if the cell is shared
      for (int j = 0; j < c.net.count && n < 18; j++)
        n += snprintf(s + n, sizeof s - n, j ? "+%0*d" : "505-%0*d", c.net.code[j].digits, c.net.code[j].network);
      if (c.net.code[0].country != 505) snprintf(s, sizeof s, "%d-%0*d", c.net.code[0].country, c.net.code[0].digits, c.net.code[0].network);
      else if (c.net.count == 1 && who != CARRIERS) snprintf(s + n, sizeof s - n, " %s", CARRIER_NAMES[who]);
      g.setTextColor(who == CARRIERS ? plain : colourOf(who), TFT_BLACK);
      g.drawString(s, 6, y);
      g.setTextColor(plain, TFT_BLACK);
      g.drawNumber(c.net.area, 206, y);
      snprintf(s, sizeof s, "%lu-%lu", (unsigned long)(c.net.cell >> 8), (unsigned long)(c.net.cell & 255));
      g.setFont(&fonts::Font0);              // up to 11 characters
      g.drawString(s, 250, y);
      g.setFont(&fonts::Font2);
    } else {
      g.setTextColor(TFT_DARKGREY, TFT_BLACK);
      g.drawString(c.trying ? "reading..." : "too weak to read", 6, y);
    }
    g.setTextColor(plain, TFT_BLACK);
    snprintf(s, sizeof s, "%.1f", c.khz / 1000.0f);
    g.drawString(s, 128, y);
    g.drawNumber(c.id, 176, y);
  }
}

void screenFiveG(LovyanGFX &g, const char *place, const FiveGView *cells, int count, const char *status) {
  char s[24];
  drawFrame(g, "5G cells", status, place, CELLS);
  drawHeads(g, {{6, "Carrier"}, {70, "Band  MHz"}, {170, "Cell"}, {242, "Power"}, {276, "Quality"}});
  if (!count) drawEmpty(g, "None yet. A first look takes minutes.");
  g.setTextDatum(middle_left);
  const int f = firstRow(count, ROWS);
  drawScrollBar(g, LIST_Y, ROWS, count);
  for (int i = 0; i < std::min(count - f, ROWS); i++) {
    const FiveGView &c = cells[f + i];
    int y = LIST_Y + i * ROW + ROW / 2;
    g.setTextColor(colourOf(c.carrier), TFT_BLACK);
    g.drawString(CARRIER_NAMES[c.carrier], 6, y);
    g.setTextColor(c.age > 60 ? TFT_DARKGREY : TFT_WHITE, TFT_BLACK);
    snprintf(s, sizeof s, "n%d %.2f", c.band, c.khz / 1000.0f);
    g.drawString(s, 70, y);
    g.drawNumber(c.id, 170, y);
    snprintf(s, sizeof s, "%.0f", std::max(c.strength, 0.0f));
    g.drawString(s, 246, y);
    drawQuality(g, y, c.quality);
  }
}

static void span(char *s, size_t size, int seconds) {
  if (seconds < 100) snprintf(s, size, "%d s", seconds);
  else if (seconds < 6000) snprintf(s, size, "%d m", seconds / 60);
  else snprintf(s, size, "%d h", seconds / 3600);
}

void screenStarlink(LovyanGFX &g, const char *place, const std::vector<float> levels[STARLINK_CARRIERS], float clear, const PassView *passes, int count, const char *status) {
  static const int GRAPH_H = 24, DOWN = 2 * GRAPH_H + 4;
  static const float TOP_DB = 20;
  char s[24];
  drawFrame(g, "Starlink", status, place, CELLS);
  // Each carrier's level over the last few minutes, now at the right. The line is what counts as a signal.
  for (int c = 0; c < STARLINK_CARRIERS; c++) {
    const std::vector<float> &l = levels[c];
    const int floorY = TOP_H + 1 + (c + 1) * (GRAPH_H + 1);
    for (size_t i = 0; i < l.size(); i++) {
      int h = lroundf(std::clamp(l[i] / TOP_DB, 0.0f, 1.0f) * GRAPH_H);
      g.drawFastVLine(SCREEN_W - (int)l.size() + i, floorY - h, h, l[i] >= clear ? lgfx::color565(60, 200, 90) : lgfx::color565(70, 80, 120));
    }
    g.drawFastHLine(0, floorY - lroundf(clear / TOP_DB * GRAPH_H), SCREEN_W, TFT_DARKGREY);
    g.drawFastHLine(0, floorY, SCREEN_W, dim());
    if (l.empty()) snprintf(s, sizeof s, "%.1f", STARLINK_KHZ[c] / 1000.0f);
    else snprintf(s, sizeof s, "%.1f: %.0f dB", STARLINK_KHZ[c] / 1000.0f, std::max(l.back(), 0.0f));
    g.setTextDatum(top_left);
    g.setTextColor(TFT_WHITE);               // no background, over the graph
    g.drawString(s, 6, floorY - GRAPH_H + 2);
  }
  const int heads[] = {6, 46, 92, 146, 178, 214, 234, 271};
  static const char *const names[] = {"Ago", "Lasted", "MHz", "Cell", "Width", "dB", "Shift", "Network"};
  g.setFont(&fonts::Font0);
  g.setTextColor(TFT_DARKGREY, TFT_BLACK);
  for (int i = 0; i < 8; i++) g.drawString(names[i], heads[i], HEAD_Y + DOWN);
  g.setFont(&fonts::Font2);
  if (!count) {
    g.setTextDatum(middle_center);
    g.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    g.drawString("Nothing yet. Try outside, with open sky.", SCREEN_W / 2, (LIST_Y + DOWN + BUTTON_Y) / 2);
  }
  g.setTextDatum(middle_left);
  const int rows = (BUTTON_Y - LIST_Y - DOWN) / ROW, f = firstRow(count, rows);
  drawScrollBar(g, LIST_Y + DOWN, rows, count);
  for (int i = 0; i < std::min(count - f, rows); i++) {
    const PassView &p = passes[f + i];
    int y = LIST_Y + DOWN + i * ROW + ROW / 2;
    g.setTextColor(p.age > 15 ? TFT_LIGHTGREY : TFT_WHITE, TFT_BLACK);
    if (p.age <= 15) snprintf(s, sizeof s, "now");
    else span(s, sizeof s, p.age);
    g.drawString(s, heads[0], y);
    span(s, sizeof s, p.lasted);
    g.drawString(s, heads[1], y);
    snprintf(s, sizeof s, "%.1f", p.khz / 1000.0f);
    g.drawString(s, heads[2], y);
    g.drawNumber(lroundf(std::max(p.peak, 0.0f)), heads[5], y);
    if (p.id < 0) {
      g.drawString("no ID", heads[3], y);
      continue;
    }
    g.drawNumber(p.id, heads[3], y);
    if (p.width) snprintf(s, sizeof s, "%g", p.width);
    else snprintf(s, sizeof s, "...");
    g.drawString(s, heads[4], y);
    snprintf(s, sizeof s, "%+.1f", p.shiftKhz);
    g.drawString(s, heads[6], y);
    if (p.net.count) snprintf(s, sizeof s, "%d-%0*d", p.net.code[0].country, p.net.code[0].digits, p.net.code[0].network);
    else snprintf(s, sizeof s, "...");
    g.setTextColor(carrierOf(p.net, 0) == CARRIERS ? TFT_LIGHTGREY : colourOf(carrierOf(p.net, 0)), TFT_BLACK);
    g.drawString(s, heads[7], y);
  }
}

void screenPhones(LovyanGFX &g, const char *place, const PhoneActivity &p, uint32_t nowMs) {
  drawFrame(g, "", "", place, CELLS);
  drawPhones(g, p, nowMs);                    // the top 200 rows
}

Button screenButtonAt(int x, int y) {
  if (y < BUTTON_Y || x < 0 || x >= SCREEN_W) return NONE;
  return (Button)std::min(x / BUTTON_W, BUTTONS - 1);
}
