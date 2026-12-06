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
  // trailing comma accepted
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a',]", out);
    check(ok && same(out, {"a"}), "parse_ha_list: trailing comma accepted");
  }
  // leading comma rejected
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[,'a']", out);
    check(!ok && out.empty(), "parse_ha_list: leading comma rejected");
  }
  // doubled comma rejected
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a',,'b']", out);
    check(!ok && out.empty(), "parse_ha_list: doubled comma rejected");
  }
  // missing comma between items rejected
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a' 'b']", out);
    check(!ok && out.empty(), "parse_ha_list: missing comma rejected");
  }
  // empty quoted item is skipped
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['']", out);
    check(ok && out.empty(), "parse_ha_list: empty quoted item skipped");
  }
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a','','b']", out);
    check(ok && out.size() == 2 && out[0] == "a" && out[1] == "b",
          "parse_ha_list: empty item in list skipped");
  }
  // bare None inside list is skipped
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[None]", out);
    check(ok && out.empty(), "parse_ha_list: bare None in list skipped");
  }
  // unmatched double quote rejected (passes bracket check)
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[\"a]", out);
    check(!ok && out.empty(), "parse_ha_list: unmatched quote rejected");
  }
  // backslash at end of quoted input rejected (passes bracket check)
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a\\']", out);
    check(!ok && out.empty(), "parse_ha_list: trailing backslash rejected");
  }
  // \\u escape
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\\u00e9']", out);
    check(ok && out.size() == 1 && out[0] == std::string("\xc3\xa9"), "parse_ha_list: u escape decoded");
  }
  // \\U escape
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\\U0001f600']", out);
    check(ok && out.size() == 1 && out[0] == std::string("\xf0\x9f\x98\x80"), "parse_ha_list: U escape decoded");
  }
  // \\xa0 content asserted
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\\xa0']", out);
    check(ok && out.size() == 1 && out[0] == std::string("\xc2\xa0"), "parse_ha_list: xa0 decoded content");
  }
  // raw valid multi-byte UTF-8 item
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\xc3\xa9']", out);
    check(ok && out.size() == 1 && out[0] == std::string("\xc3\xa9"), "parse_ha_list: raw UTF-8 item");
  }
  // 255-byte prefix + 2-byte UTF-8 char = 257 bytes rejected
  {
    std::string item = std::string(255, 'a') + "\xc3\xa9";
    std::string list = "['" + item + "']";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out);
    check(!ok && out.empty(), "parse_ha_list: 257-byte item rejected");
  }
  // exactly 256 bytes accepted
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['" + std::string(256, 'a') + "']", out);
    check(ok && out.size() == 1 && out[0].size() == 256, "parse_ha_list: 256-byte item accepted");
  }
  // exactly 15 items accepted
  {
    std::string list = "[";
    for (int i = 0; i < 15; ++i) {
      if (i) list += ",";
      list += "'a'";
    }
    list += "]";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out);
    check(ok && out.size() == 15, "parse_ha_list: 15 items accepted");
  }
  // enum prefix malformed
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[<Foo>, :'x'>]", out);
    check(!ok && out.empty(), "parse_ha_list: malformed enum prefix rejected");
  }
  // enum value with spaces and ] inside quoted text
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[<Foo.Bar: 'x y] z'>]", out);
    check(ok && same(out, {"x y] z"}), "parse_ha_list: enum value with spaces and bracket");
  }
  // enum value with spaces
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[<ColorMode.HS: 'hs value'>]", out);
    check(ok && same(out, {"hs value"}), "parse_ha_list: enum value with space");
  }
  // escape rejection: surrogate
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\\ud800']", out);
    check(!ok && out.empty(), "parse_ha_list: surrogate escape rejected");
  }
  // escape rejection: scalar too large
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\\U00110000']", out);
    check(!ok && out.empty(), "parse_ha_list: out-of-range scalar rejected");
  }
  // escape rejection: truncated u
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\\u12']", out);
    check(!ok && out.empty(), "parse_ha_list: truncated u escape rejected");
  }
  // escape rejection: non-hex x
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\\xzz']", out);
    check(!ok && out.empty(), "parse_ha_list: non-hex x escape rejected");
  }
  // escape rejection: unknown escape
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['\\q']", out);
    check(!ok && out.empty(), "parse_ha_list: unknown escape rejected");
  }
  // enum prefix shape: space in prefix
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[<Foo Bar: 'x'>]", out);
    check(!ok && out.empty(), "parse_ha_list: enum prefix with space rejected");
  }
  // enum prefix shape: leading digit
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("[<1Foo: 'x'>]", out);
    check(!ok && out.empty(), "parse_ha_list: enum prefix leading digit rejected");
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
  // empty items are skipped
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['', '?', 'Pulse?Fast']", out);
    check(ok && out.size() == 2, "parse_ha_list: empty items skipped");
  }
  // raw tab allowed inside quoted item
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a\tb']", out);
    check(ok && out.size() == 1 && out[0] == std::string("a\tb"),
          "parse_ha_list: raw tab allowed");
  }
  // truncate: 15 valid + malformed tail -> 15
  {
    std::string list = "[";
    for (int i = 0; i < 15; ++i) {
      if (i) list += ",";
      list += "'a'";
    }
    list += ",foo";
    list += "]";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out, 15, 256, true);
    check(ok && out.size() == 15, "parse_ha_list: truncate 15 + malformed tail");
  }
  // truncate: 15 valid + doubled comma tail -> 15
  {
    std::string list = "[";
    for (int i = 0; i < 15; ++i) {
      if (i) list += ",";
      list += "'a'";
    }
    list += ",,";
    list += "]";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out, 15, 256, true);
    check(ok && out.size() == 15, "parse_ha_list: truncate 15 + doubled comma tail");
  }
  // truncate policy: 16 valid items -> first 15 kept
  {
    std::string list = "[";
    for (int i = 0; i < 16; ++i) {
      if (i) list += ",";
      list += "'a'";
    }
    list += "]";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out, 15, 256, true);
    check(ok && out.size() == 15, "parse_ha_list: truncate keeps first 15 of 16");
  }
  // truncate policy: malformed 5th still fails closed
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['a','b','c','d',foo]", out, 15, 256, true);
    check(!ok && out.empty(), "parse_ha_list: truncate malformed 5th fails closed");
  }
  // raw control char inside quoted item rejected (LF)
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list("['Pulse','Raw\nBreak','Rainbow']", out);
    check(!ok && out.empty(), "parse_ha_list: raw LF in quoted item rejected");
  }
  // raw control char NUL rejected
  {
    std::string list = "['Pulse','Raw";
    list += std::string(1, '\0');
    list += "Break','Rainbow']";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out);
    check(!ok && out.empty(), "parse_ha_list: raw NUL in quoted item rejected");
  }
  // escaped \\n stays allowed
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['Line\nBreak'])", out);
    check(ok && out.size() == 1 && out[0] == std::string("Line\nBreak"),
          "parse_ha_list: escaped LF stays allowed");
  }

  // hex escape C0 rejected
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['\x00'])", out);
    check(!ok && out.empty(), "parse_ha_list: \\x00 rejected");
  }
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['\u0000'])", out);
    check(!ok && out.empty(), "parse_ha_list: \\u0000 rejected");
  }
  // hex escape tab accepted
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['\x09'])", out);
    check(ok && out.size() == 1 && out[0] == std::string("\t"), "parse_ha_list: \\x09 accepted");
  }
  // escaped \n accepted (already covered above, repeat for C0 policy)
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['\n'])", out);
    check(ok && out.size() == 1 && out[0] == std::string("\n", 1), "parse_ha_list: escaped LF accepted");
  }
  // C1 control rejected
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['\x85'])", out);
    check(!ok && out.empty(), "parse_ha_list: \\x85 rejected");
  }
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['\u009b'])", out);
    check(!ok && out.empty(), "parse_ha_list: \\u009b rejected");
  }
  // non-breaking space accepted
  {
    std::vector<std::string> out;
    bool ok = parse_ha_list(R"(['\u00a0'])", out);
    check(ok && out.size() == 1, "parse_ha_list: \\u00a0 accepted");
  }
  // truncate + oversize skips item
  {
    std::string list = "['" + std::string(257, 'a') + "','b']";
    std::vector<std::string> out;
    bool ok = parse_ha_list(list, out, 15, 256, true);
    check(ok && out.size() == 1 && out[0] == "b", "parse_ha_list: truncate skips oversize item");
  }

  printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures,
         failures == 1 ? "" : "s");
  return failures != 0;
}
