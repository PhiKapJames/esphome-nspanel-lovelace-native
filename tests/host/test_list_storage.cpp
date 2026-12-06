// Host-side characterization test for PSRAM-backed list storage aliases.
//
// helpers.h defines psram_string/psram_vector either as PSRAM-allocating types
// (when USE_PSRAM is defined) or as plain std::string/std::vector (host build).
// This test exercises the vector contract that the upcoming list-attribute
// migration depends on. With -DUSE_PSRAM (and the test-only heap_caps_malloc/
// free fakes in esp_heap_caps.h) it also exercises the PSRAMAllocator
// allocate/deallocate/copy/clear paths, but it is NOT a model of target PSRAM
// behaviour (no SPIRAM, no allocation limits or failure modes); target PSRAM
// allocation remains unverified.
//
// Build and run via tests/host/run.sh.

#include "helpers.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace esphome::nspanel_lovelace;

static int failures = 0;

static void check(bool ok, const char *what) {
  if (!ok) {
    printf("FAIL  %s\n", what);
    ++failures;
  } else {
    printf("ok    %s\n", what);
  }
}

int main() {
  psram_vector<psram_string> v;
  psram_vector<psram_string> expected;
  expected.reserve(15);
  for (int i = 0; i < 15; ++i) {
    psram_string s(256, 'a');
    s[0] = static_cast<char>('A' + i);
    s[255] = static_cast<char>('0' + (i % 10));
    v.push_back(s);
    expected.push_back(s);
  }

  check(v.size() == 15, "psram_vector: 15 entries pushed");
  bool content_ok = true;
  for (size_t i = 0; i < v.size(); ++i) {
    if (v[i].size() != 256 || v[i] != expected[i]) content_ok = false;
  }
  check(content_ok, "psram_vector: each entry is 256 bytes with round-tripped content");

  psram_vector<psram_string> copy = v;
  check(copy.size() == v.size(), "psram_vector: copy preserves size");
  bool copy_ok = true;
  for (size_t i = 0; i < v.size(); ++i) if (copy[i] != v[i]) copy_ok = false;
  check(copy_ok, "psram_vector: copy preserves content");

  v.clear();
  check(v.empty(), "psram_vector: clear empties the vector");
  check(v.size() == 0, "psram_vector: size zero after clear");

  // parse_ha_list specialization coverage on PSRAM types.
  {
    psram_vector<psram_string> out;
    bool ok = parse_ha_list("['a','b']", out);
    check(ok && out.size() == 2, "psram parse_ha_list: valid items");
  }
  {
    psram_vector<psram_string> out;
    bool ok = parse_ha_list("[\"One, with comma\",\"Two\"]", out);
    check(ok && out.size() == 2, "psram parse_ha_list: comma item");
  }
  {
    std::string list = "[";
    for (int i = 0; i < 16; ++i) {
      if (i) list += ",";
      list += "'a'";
    }
    list += "]";
    psram_vector<psram_string> out;
    bool ok = parse_ha_list(list, out, 15, 256, true);
    check(ok && out.size() == 15, "psram parse_ha_list: truncated 16 -> 15");
  }

  printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures,
         failures == 1 ? "" : "s");
  return failures != 0;
}
