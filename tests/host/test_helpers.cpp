// Host-side unit tests for the pure string/number helpers in helpers.h.
//
// helpers.h only needs the ESP-IDF heap_caps entry points (see esp_heap_caps.h
// next to this file), so it compiles on the host and these run without a
// device. Build and run with ./run.sh.
//
// They target the upstream PR #78 crash fixes: split_str item handling and the
// non-throwing str_to_* / value_or_default parsers. The ESPHome-API-dependent
// half of that PR (Entity::get_attribute reference lifetimes, the StringRef
// callback signatures) is covered only by the ESP-IDF build, not here.

#include "helpers.h"

#include <climits>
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

static std::vector<std::string> split(const std::string &s, char delim,
                                      uint16_t max_items = UINT16_MAX) {
  std::vector<std::string> out;
  split_str(delim, s, out, max_items);
  return out;
}

static void test_split_str() {
  // A string with no delimiter yields one item; it used to yield none, which
  // dropped the only entry of a single-option select or one-entry list.
  check(split("one", ',') == std::vector<std::string>{"one"},
        "split_str: no delimiter yields the whole string");

  // Empty entries are dropped (unchanged), but an entry after an empty one is no
  // longer dropped with it: "a,,b" used to collapse to just ["a"].
  check(split("a,,b", ',') == std::vector<std::string>{"a", "b"},
        "split_str: item after an empty entry is no longer dropped");
  check(split(",a", ',') == std::vector<std::string>{"a"},
        "split_str: leading empty entry is dropped");

  // A trailing delimiter used to append a phantom item copied from the stale
  // `item` variable left over from the last loop pass.
  check(split("a,", ',') == std::vector<std::string>{"a"},
        "split_str: trailing delimiter adds no phantom item");

  check(split(",,", ',').empty(), "split_str: delimiters only yield no items");
  check(split("", ',').empty(), "split_str: empty string yields no items");

  // max_items caps the delimiter-terminated items but never suppresses the
  // remainder after the last delimiter. Pre-existing quirk, pinned because the
  // behaviour changed shape around it and nothing here covered it.
  check(split("a,b,c,d", ',', 2) == std::vector<std::string>{"a", "b"},
        "split_str: max_items truncates while delimiters remain");
  check(split("a,b,c", ',', 2) == std::vector<std::string>{"a", "b", "c"},
        "split_str: max_items does not drop the final remainder");

  // The index lookups that used to abort now bail out instead; this is the
  // contract those callers rely on.
  auto modes = split("auto,off,", ',');
  uint8_t index = 3;
  check(modes.size() == 2 && modes.size() <= index,
        "split_str: out-of-range mode index is detectable by the caller");
}

static void test_str_to_number() {
  // ESP-IDF builds with -fno-exceptions, so std::stoi/stof/stod abort on these
  // inputs; the replacements must return false instead of aborting.
  int parsed = 0;
  check(!str_to_int("", parsed), "str_to_int: empty string fails");
  check(!str_to_int("abc", parsed), "str_to_int: non-numeric fails");
  check(str_to_int("12abc", parsed) == false,
        "str_to_int: trailing junk fails");
  check(str_to_int("-5", parsed) && parsed == -5,
        "str_to_int: negative value");
  check(str_to_int(" 42", parsed) && parsed == 42,
        "str_to_int: leading whitespace");
  check(str_to_int("ff", parsed, 16) && parsed == 255,
        "str_to_int: explicit base");

  float parsed_f = 0.0f;
  check(!str_to_float("", parsed_f), "str_to_float: empty string fails");
  check(!str_to_float("nope", parsed_f),
        "str_to_float: non-numeric fails");
  check(str_to_float("0.5", parsed_f) && parsed_f == 0.5f,
        "str_to_float: decimal value");

  double parsed_d = 0.0;
  check(!str_to_double("", parsed_d),
        "str_to_double: empty string fails");
  check(str_to_double("2.25", parsed_d) && parsed_d == 2.25,
        "str_to_double: decimal value");

  check(!str_to_int(std::string("0\0x", 3), parsed), "int rejects embedded NUL");
  check(str_to_int(std::to_string(INT_MIN), parsed) && parsed == INT_MIN, "int minimum");
  check(str_to_int(std::to_string(INT_MAX), parsed) && parsed == INT_MAX, "int maximum");
  check(!str_to_float(std::string("1\0x", 3), parsed_f), "float rejects embedded NUL");
  check(!str_to_double(std::string("1\0x", 3), parsed_d), "double rejects embedded NUL");
  check(!str_to_float("1e-999", parsed_f), "float rejects underflow");
  check(!str_to_double("1e-999", parsed_d), "double rejects underflow");
  check(!str_to_float("nan", parsed_f), "float rejects NaN");
  check(!str_to_double("inf", parsed_d), "double rejects infinity");

  // strtol saturates at LONG_MAX, but our wrapper rejects overflow so callers
  // never act on a wrapped value. ESP-IDF's std::stoi would have thrown and
  // aborted under -fno-exceptions. Pinned so a later change to allow overflow
  // is visible.
  check(!str_to_int("99999999999999999999", parsed),
        "str_to_int: overflow fails");
}

static void test_value_or_default() {
  check(value_or_default(std::string(""), 7) == 7,
        "value_or_default: empty string returns the default");
  check(value_or_default(std::string("abc"), 7) == 7,
        "value_or_default: non-numeric returns the default");
  check(value_or_default(std::string("12"), 7) == 12,
        "value_or_default: numeric string is parsed");
  check(value_or_default(std::string("-3"), 7) == -3,
        "value_or_default: negative value");
  check(value_or_default(std::string(""), 3.5) == 3.5,
        "value_or_default(double): empty string returns the default");
  check(value_or_default(std::string("1.25"), 3.5) == 1.25,
        "value_or_default(double): numeric string is parsed");
  check(value_or_default(std::string(""), 4U) == 4U,
        "value_or_default(unsigned): empty string returns the default");
}

static void test_replace_first() {
  // Long weekday/month names are tried first; a successful replacement must
  // suppress the short-name pass, or "Monday" -> "Montag" becomes "Mo tag".
  std::string s = "Monday";
  if (!replace_first(s, "Monday", "Montag"))
    replace_first(s, "Mon", "Mo");
  check(s == "Montag", "replace_first: long name wins over short name");

  s = "Mon";
  check(!replace_first(s, "Monday", "Montag"),
        "replace_first: reports a missing long name");
  check(replace_first(s, "Mon", "Mo"),
        "replace_first: reports a short-name match");
  check(s == "Mo", "replace_first: short name used when long name absent");
}

static void test_expand_unpadded_day() {
  // The screensaver date path pre-resolves the glibc "%-d" padding flag, which
  // ESP-IDF's strftime rejects; a failed ::strftime makes ESPHome core return the
  // literal "ERROR" in place of the whole date. See update_datetime().
  //
  // Assert the normalized format string, not a rendered date: host glibc already
  // understands "%-d" and would render correctly even if the substitution never ran.
  std::string s = "%B %-d, %Y";
  expand_unpadded_day(s, 3);
  check(s == "%B 3, %Y", "expand_unpadded_day: padding token resolved");

  s = "%-d/%-d";
  expand_unpadded_day(s, 12);
  check(s == "12/12", "expand_unpadded_day: every occurrence resolved");

  s = "%-d";
  expand_unpadded_day(s, 3);
  check(s == "3", "expand_unpadded_day: token as the whole format");

  s = "%A, %B %d, %Y";
  expand_unpadded_day(s, 3);
  check(s == "%A, %B %d, %Y", "expand_unpadded_day: padded %d left alone");

  // "%%" is a literal percent; expanding inside it would leave "%3", which strftime
  // rejects and so still renders as "ERROR".
  s = "%%-d";
  expand_unpadded_day(s, 3);
  check(s == "%%-d", "expand_unpadded_day: %% escape left intact");

  s = "%%%-d";
  expand_unpadded_day(s, 3);
  check(s == "%%3", "expand_unpadded_day: escape followed by an active token");

  // "%E%" is a complete conversion, so the "-d" after it is literal text.
  s = "%E%-d";
  expand_unpadded_day(s, 3);
  check(s == "%E%-d", "expand_unpadded_day: token after a modified conversion left intact");

  // Skip newlib's '+' and conservatively skip glibc flags so their percent
  // conversions never expose a false "%-d" match.
  s = "%B %+%-d, %Y";
  expand_unpadded_day(s, 3);
  check(s == "%B %+%-d, %Y", "expand_unpadded_day: '+' conversion left intact");
  s = "%#%-d %^%-d";
  expand_unpadded_day(s, 3);
  check(s == "%#%-d %^%-d", "expand_unpadded_day: '#'/'^' conversions left intact");

  // The shim does not implement widths or combinations of padding flags.
  s = "%_d %0d %2d %-2d %-0d %-d";
  expand_unpadded_day(s, 3);
  check(s == "%_d %0d %2d %-2d %-0d 3", "expand_unpadded_day: only plain %-d expands");

  s = "%-m";
  expand_unpadded_day(s, 3);
  check(s == "%-m", "expand_unpadded_day: other padding flags untouched");

  // Incomplete tails must be copied without reading past the end.
  s = "%";
  expand_unpadded_day(s, 3);
  check(s == "%", "expand_unpadded_day: lone trailing percent");
  s = "%-";
  expand_unpadded_day(s, 3);
  check(s == "%-", "expand_unpadded_day: trailing flag");
  s = "%%%";
  expand_unpadded_day(s, 3);
  check(s == "%%%", "expand_unpadded_day: bare percent run");
}

static void test_expand_unpadded_hour() {
  for (auto sample : {std::pair<int, const char *>{0, "12"}, {1, "1"}, {12, "12"}, {13, "1"}, {23, "11"}}) {
    std::string format = "%-I:%M";
    expand_unpadded_hour(format, sample.first);
    check(format == std::string(sample.second) + ":%M", "expand_unpadded_hour: 12-hour boundaries");
  }
  std::string format = "%%-I %E%-I %%-I %I %-I";
  expand_unpadded_hour(format, 9);
  check(format == "%%-I %E%-I %%-I %I 9", "expand_unpadded_hour: escaped and padded formats preserved");
}

static void test_translate_date_name_pair() {
  std::string s = "Monday Mon";
  translate_date_name_pair(s, "Monday", "Montag", "Mon", "Mo");
  check(s == "Montag Mo",
        "translate_date_name_pair: mixed long then short translates both names");

  s = "Mon Monday";
  translate_date_name_pair(s, "Monday", "Montag", "Mon", "Mo");
  check(s == "Mo Montag",
        "translate_date_name_pair: mixed short then long translates both names");

  s = "January Jan";
  translate_date_name_pair(s, "January", "Janvier", "Jan", "Janv.");
  check(s == "Janvier Janv.",
        "translate_date_name_pair: mixed month names translate both forms");

  s = "May May";
  translate_date_name_pair(s, "May", "Mai", "May", "Mai");
  check(s == "Mai Mai",
        "translate_date_name_pair: May has no distinct short name");

  s = "Monday";
  translate_date_name_pair(s, "Monday", "Montag", "Mon", "Mo");
  check(s == "Montag",
        "translate_date_name_pair: short pass cannot corrupt translated long name");

  s = "Mon";
  translate_date_name_pair(s, "Monday", "Montag", "Mon", "Mo");
  check(s == "Mo", "translate_date_name_pair: short-only format still works");
}

static void test_convert_python_arr_str() {
  check(convert_python_arr_str("") == "", "convert_python_arr_str: empty input");
  check(convert_python_arr_str("['a','b']") == "a,b",
        "convert_python_arr_str: quoted list is flattened");
  check(convert_python_arr_str("[1,2]") == "[1,2]",
        "convert_python_arr_str: unquoted list has no matching quotes and is returned as-is");

  // "[x]" has no closing quote pair: the old code called back() on an empty
  // string here, which is undefined behaviour. It must return the input instead.
  check(convert_python_arr_str("[x]") == "[x]",
        "convert_python_arr_str: malformed input returns unchanged");

  // Empty entries are skipped, matching the pre-existing "ignore empty entries"
  // behaviour of this function.
  check(convert_python_arr_str("['a','','b']") == "a,b",
        "convert_python_arr_str: empty entries skipped");
}

static void test_redact_incoming_pin() {
  // The generic "TFT CMD IN" trace must not print an entered PIN. The alarm
  // numpad (arm_*/disarm) and the cardUnlock card both send the typed digits as
  // the last field of a buttonPress2, so those are the only messages redacted.
  check(redact_incoming_pin("event,buttonPress2,navigate.x,cardUnlock-unlock,1234") ==
            "event,buttonPress2,navigate.x,cardUnlock-unlock,[redacted]",
        "redact: cardUnlock PIN replaced");
  check(redact_incoming_pin("event,buttonPress2,alarm.x,disarm,4321") ==
            "event,buttonPress2,alarm.x,disarm,[redacted]",
        "redact: disarm code replaced");
  check(redact_incoming_pin("event,buttonPress2,alarm.x,arm_home,8") ==
            "event,buttonPress2,alarm.x,arm_home,[redacted]",
        "redact: single-digit arm code replaced");
  check(redact_incoming_pin("event,buttonPress2,alarm.x,arm_away,0123") ==
            "event,buttonPress2,alarm.x,arm_away,[redacted]",
        "redact: leading-zero code replaced");
  check(redact_incoming_pin("event,buttonPress2,alarm.x,arm_night,9") ==
            "event,buttonPress2,alarm.x,arm_night,[redacted]",
        "redact: arm_night code replaced");
  check(redact_incoming_pin("event,buttonPress2,alarm.x,arm_vacation,9") ==
            "event,buttonPress2,alarm.x,arm_vacation,[redacted]",
        "redact: arm_vacation code replaced");

  // An empty code has nothing to hide; leaving the message byte-identical keeps
  // the trace honest for the no-code arm path.
  check(redact_incoming_pin("event,buttonPress2,alarm.x,disarm,") ==
            "event,buttonPress2,alarm.x,disarm,",
        "redact: empty code left unchanged");

  // Non-code presses and non-button events are logged verbatim.
  check(redact_incoming_pin("event,buttonPress2,light.x,toggle,turn_on") ==
            "event,buttonPress2,light.x,toggle,turn_on",
        "redact: ordinary press left unchanged");
  check(redact_incoming_pin("event,buttonPress2,media.x,media_action,next") ==
            "event,buttonPress2,media.x,media_action,next",
        "redact: media action left unchanged");
  check(redact_incoming_pin("event,pageOpenDetail,light.x,bulb") ==
            "event,pageOpenDetail,light.x,bulb",
        "redact: pageOpenDetail left unchanged");

  // Malformed/short frames must not read past the end or shift fields.
  check(redact_incoming_pin("") == "", "redact: empty message");
  check(redact_incoming_pin("event") == "event", "redact: single token");
  check(redact_incoming_pin("event,buttonPress2,alarm.x,disarm") ==
            "event,buttonPress2,alarm.x,disarm",
        "redact: buttonPress2 with no value field left unchanged");

  // Shape guard: only the buttonPress2 event shape carries typed codes, so a
  // code-bearing word in some other record's field must not be redacted.
  check(redact_incoming_pin("internal,alarm.x,disarm,9999") ==
            "internal,alarm.x,disarm,9999",
        "redact: non-buttonPress2 record with a disarm field left unchanged");
  check(redact_incoming_pin("event,pageOpenDetail,navigate.vault,cardUnlock-unlock,1234") ==
            "event,pageOpenDetail,navigate.vault,cardUnlock-unlock,1234",
        "redact: non-buttonPress2 event with an unlock field left unchanged");
}

int main() {
  test_split_str();
  test_str_to_number();
  test_value_or_default();
  test_replace_first();
  test_expand_unpadded_day();
  test_expand_unpadded_hour();
  test_translate_date_name_pair();
  test_convert_python_arr_str();
  test_redact_incoming_pin();

  printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures,
         failures == 1 ? "" : "s");
  return failures != 0;
}
