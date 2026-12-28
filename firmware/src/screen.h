// Everything drawn on the 320x240 screen.
#pragma once
#include <M5GFX.h>
#include <vector>
#include "network.h"
#include "phones.h"
#include "places.h"
#include "starlink.h"

enum { SCREEN_W = 320, SCREEN_H = 240 };
enum Button { COMPARE, CELLS, PLACE, BUTTONS, NONE = BUTTONS };

struct BlockView { const Block *block; bool measured; float strength, busy; };   // busy -1: too weak to tell
struct CellView { Carrier carrier; int band; float mhz; int id; float strength; int age; float wide; int antennas; float quality; };   // id -1: none heard yet; age in seconds; wide 0: not read yet;
                                                       // strength and quality in dB

struct NetworkView { int khz, id, age, width; bool trying; NetworkInfo net; };   // width in MHz
struct FiveGView { Carrier carrier; int band, khz, id, age; float strength, quality; };
struct PassView { int age, lasted, khz, id; float peak, shiftKhz, width; NetworkInfo net; };   // times in seconds

// Which carrier a network code belongs to, or CARRIERS if none of the three.
Carrier carrierOf(const NetworkInfo &net, int i);

void screenCompare(LovyanGFX &g, const char *place, const BlockView *blocks, int count, int measuring);
void screenCells(LovyanGFX &g, const char *place, const CellView *cells, int count, const char *status);
void screenNetworks(LovyanGFX &g, const char *place, const NetworkView *cells, int count, const char *status);
void screenFiveG(LovyanGFX &g, const char *place, const FiveGView *cells, int count, const char *status);
// Levels are dB above noise, newest last, up to one a column of the screen.
void screenStarlink(LovyanGFX &g, const char *place, const std::vector<float> levels[STARLINK_CARRIERS], float clear, const PassView *passes, int count, const char *status);
// Phones nearby (phones_page.h) above the usual buttons.
void screenPhones(LovyanGFX &g, const char *place, const PhoneActivity &p, uint32_t nowMs);
Button screenButtonAt(int x, int y);
// Lists longer than the screen scroll by dragging them. Back to the top, as on a new page.
void screenScrollTop();
// Follows a touch: true if the list moved, so the page needs drawing again.
bool screenDrag(bool pressed, bool held, int y);
