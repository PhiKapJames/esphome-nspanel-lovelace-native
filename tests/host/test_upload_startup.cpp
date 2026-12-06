#include "upload_startup.h"
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <vector>

using namespace esphome::nspanel_lovelace;

static void feed(UploadStartupCollector &c, const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len; ++i) c.add(data[i]);
}

int main() {
  // Real Nextion startup frame: 0x00 0x00 0x00 0xFF 0xFF 0xFF
  {
    UploadStartupCollector c;
    const uint8_t frame[] = {0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF};
    feed(c, frame, sizeof(frame));
    assert(c.found());
  }
  // Real Nextion ready frame: 0x88 0xFF 0xFF 0xFF
  {
    UploadStartupCollector c;
    const uint8_t frame[] = {0x88, 0xFF, 0xFF, 0xFF};
    feed(c, frame, sizeof(frame));
    assert(c.found());
  }
  // ASCII "startup" must NOT be accepted (regression for the old substring check).
  {
    UploadStartupCollector c;
    const char *s = "garbage startup more";
    for (const char *p = s; *p; ++p) c.add(static_cast<uint8_t>(*p));
    assert(!c.found());
  }
  // Fragmented bytes / noise before frame.
  {
    UploadStartupCollector c;
    const uint8_t noise[] = {0x01, 0x02, 0xFF, 0x00};
    feed(c, noise, sizeof(noise));
    assert(!c.found());
    const uint8_t frame[] = {0x88, 0xFF, 0xFF, 0xFF};
    feed(c, frame, sizeof(frame));
    assert(c.found());
  }
  // Incomplete frame is not a match.
  {
    UploadStartupCollector c;
    const uint8_t partial[] = {0x88, 0xFF, 0xFF};
    feed(c, partial, sizeof(partial));
    assert(!c.found());
  }
  // Wrong trailing bytes do not match.
  {
    UploadStartupCollector c;
    const uint8_t bad[] = {0x88, 0xFF, 0xFF, 0x00};
    feed(c, bad, sizeof(bad));
    assert(!c.found());
  }
  // Startup frame can be preceded by other bytes.
  {
    UploadStartupCollector c;
    const uint8_t bytes[] = {0x55, 0xAA, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF};
    feed(c, bytes, sizeof(bytes));
    assert(c.found());
  }
  puts("ok    upload startup");
}
