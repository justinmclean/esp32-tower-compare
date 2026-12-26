// Checks the frequency lists: in range, in order, no overlaps, and small enough for the screen.
//   c++ -std=c++17 -Ifirmware/src -Ifirmware/components/receiver/include test/places_test.cpp -o /tmp/places_test && /tmp/places_test
#include <cassert>
#include <cstdio>
#include <cstring>
#include "places.h"
#include "receiver.h"

int main() {
  for (int p = 0; p < PLACE_COUNT; p++) {
    const Place &place = PLACES[p];
    assert(place.count <= 16);               // main.cpp keeps 16
    assert(strlen(place.name) <= 10);        // fits its button
    bool band7[CARRIERS] = {}, any[CARRIERS] = {};
    for (int i = 0; i < place.count; i++) {
      const Block &b = place.blocks[i];
      int low = b.band == 3 ? 1805 : b.band == 1 ? 2110 : 2620, high = b.band == 3 ? 1880 : b.band == 1 ? 2170 : 2690;
      assert(b.band == 1 || b.band == 3 || b.band == 7);
      assert(b.from >= low && b.to <= high && b.from < b.to && b.to - b.from <= 25);
      assert(b.to > (int)RECEIVER_MIN_MHZ - 6 && b.from < (int)RECEIVER_MAX_MHZ);
      assert(!b.khz || (b.khz > b.from * 1000 && b.khz < b.to * 1000));
      for (int j = 0; j < i; j++) assert(b.from >= place.blocks[j].to || b.to <= place.blocks[j].from);
      any[b.carrier] = true;
      band7[b.carrier] |= b.band == 7;
    }
    for (bool a : any) assert(a);
    assert(band7[TELSTRA] && band7[OPTUS] && !band7[VODAFONE]);
    printf("%-10s %d blocks\n", place.name, place.count);
  }
}
