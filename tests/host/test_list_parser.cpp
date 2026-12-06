// Host-side unit tests for parse_ha_list in helpers.h.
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

static bool same(const std::vector<std::string> &a, const std::vector<std::string> &b) {
  return a == b;
}

int main() {
  // basic two items
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a','b']", out);
    check(ok && same(out, {"a", "b"}), "parse_ha_list: ['a','b']");
  }
  // comma inside quoted item
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[\"One, with comma\",\"Two\"]", out);
    check(ok && same(out, {"One, with comma", "Two"}), "parse_ha_list: comma in item");
  }
  // escaped quote
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['esc\\'aped']", out);
    check(ok && same(out, {"esc'aped"}), "parse_ha_list: escaped quote");
  }
  // enum members
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[<ColorMode.HS: 'hs'>, <ColorMode.COLOR_TEMP: 'color_temp'>]", out);
    check(ok && same(out, {"hs", "color_temp"}), "parse_ha_list: enum members");
  }
  // empty list
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[]", out);
    check(ok && out.empty(), "parse_ha_list: []");
  }
  // None
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("None", out);
    check(ok && out.empty(), "parse_ha_list: None");
  }
  // none
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("none", out);
    check(ok && out.empty(), "parse_ha_list: none");
  }
  // empty string
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("", out);
    check(ok && out.empty(), "parse_ha_list: empty string");
  }
  // malformed
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a", out);
    check(!ok && out.empty(), "parse_ha_list: malformed returns false/empty");
  }
  // 16 items
  {
    std::string list = "[";
    for (int i = 0; i < 16; ++i) {
      if (i) list += ",";
      list += "'a'";
    }
    list += "]";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out);
    check(!ok && out.empty(), "parse_ha_list: 16 items rejected");
  }
  // 257-byte item
  {
    std::string list = "['" + std::string(257, 'a') + "']";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out);
    check(!ok && out.empty(), "parse_ha_list: 257-byte item rejected");
  }
  // invalid UTF-8
  {
    std::string list = "['Pulse','" + std::string("\xc0\xaf") + "','Rainbow']";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out);
    check(!ok && out.empty(), "parse_ha_list: invalid UTF-8 rejected");
  }
  // spaces around
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("  [ 'a' , 'b' ]  ", out);
    check(ok && same(out, {"a", "b"}), "parse_ha_list: surrounding spaces");
  }
  // escaped unicode
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['Warm\xa0White'])", out);
    check(ok && out.size() == 1, "parse_ha_list: hex escape accepted");
  }

  printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures,
         failures == 1 ? "" : "s");
  return failures != 0;
}