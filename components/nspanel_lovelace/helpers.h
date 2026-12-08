#pragma once

#include "defines.h"
#include "esphome/core/defines.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctype.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdint.h>
#include <string>
#include <time.h>
#include <vector>

namespace esphome {
namespace nspanel_lovelace {

// see: https://stackoverflow.com/a/13890501/2634818
inline bool replace_first(
    std::string &s, std::string const &toReplace,
    std::string const &replaceWith) {
  std::size_t pos = s.find(toReplace);
  if (pos == std::string::npos)
    return false;
  s.replace(pos, toReplace.length(), replaceWith);
  return true;
}

// see: https://stackoverflow.com/a/13890501/2634818
inline void replace_all(
    std::string &s, std::string const &toReplace,
    std::string const &replaceWith) {
  std::string buf;
  std::size_t pos = 0;
  std::size_t prevPos;

  // Reserves rough estimate of final size of string.
  buf.reserve(s.size());

  while (true) {
    prevPos = pos;
    pos = s.find(toReplace, pos);
    if (pos == std::string::npos)
      break;
    buf.append(s, prevPos, pos - prevPos);
    buf += replaceWith;
    pos += toReplace.size();
  }

  buf.append(s, prevPos, s.size() - prevPos);
  s.swap(buf);
}

// newlib rejects unpadded directives; preserve escaped conversions while expanding them.
inline void expand_unpadded_value(std::string &format, const char *directive, uint8_t value) {
  if (format.find(directive) == std::string::npos)
    return;

  std::string out;
  out.reserve(format.size());
  std::size_t i = 0;
  while (i < format.size()) {
    if (format[i] != '%') {
      out += format[i++];
      continue;
    }
    if (format.compare(i, 3, directive) == 0) {
      out += std::to_string(value);
      i += 3;
      continue;
    }
    // Skip flags, width, and E/O so a percent conversion (e.g. %E%) stays intact.
    // Accept extra flags only for skipping, not for rewriting a conversion.
    std::size_t j = i + 1;
    while (j < format.size() && (format[j] == '-' || format[j] == '_' || format[j] == '0' ||
                                 format[j] == '^' || format[j] == '#' || format[j] == '+'))
      j++;
    while (j < format.size() && format[j] >= '0' && format[j] <= '9')
      j++;
    if (j < format.size() && (format[j] == 'E' || format[j] == 'O'))
      j++;
    const std::size_t end = (j < format.size()) ? j + 1 : j;
    out.append(format, i, end - i);
    i = end;
  }
  format.swap(out);
}

inline void expand_unpadded_day(std::string &format, uint8_t day_of_month) {
  expand_unpadded_value(format, "%-d", day_of_month);
}

inline void expand_unpadded_hour(std::string &format, uint8_t hour) {
  expand_unpadded_value(format, "%-I", hour % 12 == 0 ? 12 : hour % 12);
}

template<typename StringT>
inline void replace_all(StringT &s, const char oldChar, const char newChar) {
  for (size_t pos = 0; (pos = s.find(oldChar, pos)) != StringT::npos; ++pos) {
    s[pos] = newChar;
  }
}

// Mixed formats such as "%A %a" render both names. Mark the long name before
// translating the short one so the short pass cannot corrupt the translation.
inline void translate_date_name_pair(
    std::string &s, const char *long_name, const char *long_translation,
    const char *short_name, const char *short_translation) {
  const std::string long_marker(1, '\x01');
  const std::string short_marker(1, '\x02');
  replace_first(s, long_name, long_marker);
  replace_first(s, short_name, short_marker);
  replace_first(s, long_marker, long_translation);
  replace_first(s, short_marker, short_translation);
}

inline const char* value_or_empty(const char* s) {
  return s == nullptr ? "" : s; 
}

template<typename StringT>
inline unsigned long value_or_default(const StringT &str, unsigned long default_value) {
  return str.empty() || (str[0] != '-' && str[0] != '+' && !isdigit(str[0]))
    ? default_value : strtoul(str.c_str(), nullptr, 10);
}

template<typename StringT>
inline int value_or_default(const StringT &str, int default_value) {
  return str.empty() || (str[0] != '-' && str[0] != '+' && !isdigit(str[0]))
    ? default_value : static_cast<int>(strtol(str.c_str(), nullptr, 10));
}

template<typename StringT>
inline unsigned int value_or_default(const StringT &str, unsigned int default_value) {
  return static_cast<unsigned int>(value_or_default(str, static_cast<unsigned long>(default_value)));
}

template<typename StringT>
inline double value_or_default(const StringT &str, double default_value) {
  return str.empty() || (str[0] != '-' && str[0] != '+' && !isdigit(str[0]))
    ? default_value : strtod(str.c_str(), nullptr);
}

inline uint16_t rgb_dec565(uint8_t red, uint8_t green, uint8_t blue) {
  return ((red >> 3) << 11) | ((green >> 2) << 5) | ((blue >> 3));
}

// note: h,s,v should all be between 0 and 1
inline std::vector<uint8_t> hsv2rgb(double h, double s, double v) {
  if (s <= 0.0) {
    auto val = static_cast<uint8_t>(round(v * 255));
    return {val,val,val};
  }

  auto i = static_cast<uint32_t>(h * 6.0);
  double
      f = (h * 6.0) - i,
      p = v * (1.0 - s),
      q = v * (1.0 - (s * f)),
      t = v * (1.0 - (s * (1.0 - f)));

  double r = 0, g = 0, b = 0;
  switch(i)
  {
    case 0: r = v, g = t, b = p; break;
    case 1: r = q, g = v, b = p; break;
    case 2: r = p, g = v, b = t; break;
    case 3: r = p, g = q, b = v; break;
    case 4: r = t, g = p, b = v; break;
    default: r = v, g = p, b = q; break;
  }

  return {
      static_cast<uint8_t>(round(r * 255)), 
      static_cast<uint8_t>(round(g * 255)), 
      static_cast<uint8_t>(round(b * 255))};
}

// note: x,y should be between 0 and 1, wh (width/height) default is 160
inline std::vector<uint8_t> xy_to_rgb(double x, double y, float wh) {
  double r = wh / 2;
  x = round((x - r) / r * 100) / 100;
  y = round((r - y) / r * 100) / 100;

  r = sqrt((x * x) + (y * y));
  return hsv2rgb(
      std::fmod((atan2(y, x) * (180 / M_PI)) + 360, 360) / 360,
      (r > 1 ? 0 : r),
      1);
}

template<typename StringT = std::string>
inline bool parse_rgb_color(const StringT &value, uint8_t &red, uint8_t &green, uint8_t &blue) {
  std::string s;
  s.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    const char c = value[i];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') s.push_back(c);
  }
  if (s.size() >= 2 && s.front() == '[' && s.back() == ']') {
    s = s.substr(1, s.size() - 2);
  }
  if (s.empty()) return false;

  std::array<std::string, 3> parts;
  size_t start = 0;
  for (size_t i = 0; i < 3; ++i) {
    const size_t end = s.find(',', start);
    if ((end == std::string::npos) != (i == 2)) return false;
    const size_t count = (end == std::string::npos) ? (s.size() - start) : (end - start);
    if (count == 0) return false;
    parts[i].assign(s.data() + start, count);
    if (end != std::string::npos) start = end + 1;
  }

  const auto parse_u8 = [](const std::string &part, uint8_t &out) -> bool {
    char *end = nullptr;
    errno = 0;
    const long val = strtol(part.c_str(), &end, 10);
    if (errno == ERANGE || end == part.c_str() || end != part.c_str() + part.size()) return false;
    if (val < 0 || val > 255) return false;
    out = static_cast<uint8_t>(val);
    return true;
  };

  return parse_u8(parts[0], red) && parse_u8(parts[1], green) && parse_u8(parts[2], blue);
}

inline void rgb_to_hsv(uint8_t red, uint8_t green, uint8_t blue, double &h, double &s, double &v) {
  const double r = red / 255.0;
  const double g = green / 255.0;
  const double b = blue / 255.0;
  const double max_v = std::max(r, std::max(g, b));
  const double min_v = std::min(r, std::min(g, b));
  const double delta = max_v - min_v;
  v = max_v;
  s = max_v <= 0.0 ? 0.0 : (delta / max_v);
  if (delta <= 0.0) {
    h = 0.0;
    return;
  }
  double hue = 0.0;
  if (max_v == r) hue = (g - b) / delta + (g < b ? 6.0 : 0.0);
  else if (max_v == g) hue = (b - r) / delta + 2.0;
  else hue = (r - g) / delta + 4.0;
  h = hue / 6.0; // [0, 1)
}

template<typename StringT = std::string>
inline std::string light_dot_field(const StringT &rgb_color_attr) {
  uint8_t red = 0, green = 0, blue = 0;
  if (!parse_rgb_color(rgb_color_attr, red, green, blue)) return "disable";
  double h = 0.0, s = 0.0, v = 0.0;
  rgb_to_hsv(red, green, blue, h, s, v);
  int x = 50;
  int y = 50;
  if (s > 0.0) {
    const double angle = h * 2.0 * M_PI;
    x = static_cast<int>(std::lround(50.0 + 50.0 * s * std::cos(angle)));
    y = static_cast<int>(std::lround(50.0 - 50.0 * s * std::sin(angle)));
  }
  if (x < 0) x = 0;
  if (x > 100) x = 100;
  if (y < 0) y = 0;
  if (y > 100) y = 100;
  return std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(rgb_dec565(red, green, blue));
}

inline double scale_value(double val, std::array<double, 2> scale_from, std::array<double, 2> scale_to) {
  return
      ((val - scale_from[0]) / (scale_from[1] - scale_from[0])) * 
      (scale_to[1] - scale_to[0]) + scale_to[0];
}

template<typename StringT>
inline bool contains_value(const StringT &str, const char *value) {
  return str.find(value, 0) != StringT::npos;
}

inline bool char_printable(const char value) {
  return value >= 0x20 && value <= 0x7e;
}

inline static constexpr bool str_equal(const char *a, const char *b) {
  return a == b || (a != nullptr && b != nullptr && std::strcmp(a, b) == 0);
}

template<typename StringT = std::string>
inline void split_str(char delimiter, const StringT &str,
    std::vector<std::string> &array, uint16_t max_items = UINT16_MAX) {
  size_t pos_start = 0, pos_end = 0;
  uint16_t item_count = 0;
  while ((pos_end = str.find(delimiter, pos_start)) != StringT::npos) {
    if (item_count == max_items) return;
    if (pos_end > pos_start)
      array.emplace_back(str.data() + pos_start, pos_end - pos_start);
    pos_start = pos_end + 1;
    item_count++;
  }
  if (pos_start < str.size())
    array.emplace_back(str.data() + pos_start, str.size() - pos_start);
}

// Fixed-format fields cannot shift left when a field is empty.
template<size_t N, typename StringT = std::string>
inline bool split_fixed(char delimiter, const StringT &str, std::array<std::string, N> &fields) {
  size_t start = 0;
  for (size_t i = 0; i < N; ++i) {
    const size_t end = str.find(delimiter, start);
    if ((end == StringT::npos) != (i + 1 == N)) return false;
    // Last field (no trailing delimiter) has end == npos; clamp its length to
    // the remainder instead of letting npos - start wrap into an out-of-range read.
    const size_t count = (end == StringT::npos) ? (str.size() - start) : (end - start);
    fields[i].assign(str.data() + start, count);
    if (fields[i].empty()) return false;
    if (end != StringT::npos) start = end + 1;
  }
  return true;
}

inline size_t find_nth_of(char delimiter, uint16_t count, const std::string &str) {
  size_t pos = std::string::npos;
  if (count == 0) return pos;

  uint16_t idx = 0;
  do {
    pos = str.find(delimiter, pos + 1);
    idx++;
  } while (pos != std::string::npos && idx < count);

  return pos;
}

inline std::string to_string(const std::vector<std::string> &array, 
    char delimiter = ',', const char prepend_char = '\0', 
    const char append_char = '\0') {
  std::string output;
  if (!char_printable(delimiter)) return output;

  if (char_printable(prepend_char)) {
    output.append(1, prepend_char);
  }
  for (size_t i = 0; i < array.size(); i++) {
    output.append(array.at(i));
    if (i < array.size() - 1) {
      output.append(1, delimiter);
    }
  }
  if (char_printable(append_char)) {
    output.append(1, append_char);
  }
  return output;
}

inline std::string to_string(const std::vector<uint8_t> &array, 
    char delimiter = ',', const char prepend_char = '\0', 
    const char append_char = '\0') {
  std::vector<std::string> str_array;
  str_array.reserve(array.size());
  for (auto &&value : array) {
    str_array.push_back(std::to_string(value));
  }
  return to_string(str_array, delimiter, prepend_char, append_char);
}

inline bool psram_available() {
  return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0 && 
      heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > 0;
}

inline size_t psram_used() {
  return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) -
      heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

// Non-throwing alternatives to std::stoi/stof/stod. C++ exceptions are disabled
// on ESP-IDF so the std:: versions abort on empty or non-numeric input.
// Returns false when the string contains no convertible number, overflows,
// or contains trailing junk, so callers can distinguish "parsed zero" from
// "parse failed" instead of acting on a bogus 0.
template<typename StringT = std::string>
[[nodiscard]] inline bool str_to_int(const StringT &s, int &out, int base = 10) {
  // Normalize to std::string so this accepts std::string, psram_string and
  // char[N] literals uniformly, and keeps .size()-based embedded-NUL rejection.
  std::string tmp(s);
  char *end = nullptr;
  errno = 0;
  long val = strtol(tmp.c_str(), &end, base);
  if (errno == ERANGE || end == tmp.c_str() || end != tmp.c_str() + tmp.size()) return false;
  if (val < INT_MIN || val > INT_MAX) return false;
  out = static_cast<int>(val);
  return true;
}

template<typename StringT = std::string>
[[nodiscard]] inline bool str_to_float(const StringT &s, float &out) {
  std::string tmp(s);
  char *end = nullptr;
  errno = 0;
  const float val = strtof(tmp.c_str(), &end);
  if (errno == ERANGE || end == tmp.c_str() || end != tmp.c_str() + tmp.size()) return false;
  if (!std::isfinite(val)) return false;
  out = val;
  return true;
}

template<typename StringT = std::string>
[[nodiscard]] inline bool str_to_double(const StringT &s, double &out) {
  std::string tmp(s);
  char *end = nullptr;
  errno = 0;
  const double val = strtod(tmp.c_str(), &end);
  if (errno == ERANGE || end == tmp.c_str() || end != tmp.c_str() + tmp.size()) return false;
  if (!std::isfinite(val)) return false;
  out = val;
  return true;
}

template<typename StringT = std::string>
inline bool color_temp_kelvin_bounds(const StringT &min_value, const StringT &max_value,
                                     int &min_k, int &max_k) {
  int min_parsed = 0, max_parsed = 0;
  if (!str_to_int(min_value, min_parsed) || !str_to_int(max_value, max_parsed)) return false;
  if (min_parsed <= 0 || max_parsed <= 0 || min_parsed >= max_parsed) return false;
  min_k = min_parsed;
  max_k = max_parsed;
  return true;
}

template<typename StringT = std::string>
inline std::string color_temp_kelvin_slider(const StringT &min_value, const StringT &max_value,
                                            const StringT &kelvin_value) {
  int min_k = 0, max_k = 0, kelvin = 0;
  if (!color_temp_kelvin_bounds(min_value, max_value, min_k, max_k)) return "disable";
  if (!str_to_int(kelvin_value, kelvin) || kelvin <= 0) return "disable";
  const double clamped = std::clamp(static_cast<double>(kelvin),
                                    static_cast<double>(min_k),
                                    static_cast<double>(max_k));
  // slider 0 = max_k (cool), slider 100 = min_k (warm)
  const int scaled = static_cast<int>(round(scale_value(clamped,
      {static_cast<double>(max_k), static_cast<double>(min_k)}, {0.0, 100.0})));
  return std::to_string(std::clamp(scaled, 0, 100));
}

template<typename StringT = std::string>
inline bool slider_to_color_temp_kelvin(const StringT &min_value, const StringT &max_value,
                                        int slider, int &out_kelvin) {
  int min_k = 0, max_k = 0;
  if (!color_temp_kelvin_bounds(min_value, max_value, min_k, max_k)) return false;
  if (slider < 0 || slider > 100) return false;
  const double kelvin = scale_value(static_cast<double>(slider), {0.0, 100.0},
      {static_cast<double>(max_k), static_cast<double>(min_k)});
  out_kelvin = static_cast<int>(round(std::clamp(kelvin,
      static_cast<double>(min_k), static_cast<double>(max_k))));
  return true;
}

// Python str repr uses fixed-width hex escapes for non-printable scalars.
// Mirrors the decoder in entity.cpp so the host parser can exercise it.
inline bool decode_ha_list_escape(const std::string &value, size_t &pos, size_t digits, char *bytes, size_t &length) {
  if (value.size() - pos < digits) return false;
  uint32_t scalar = 0;
  for (size_t i = 0; i < digits; ++i) {
    const char c = value[pos++];
    unsigned digit;
    if (c >= '0' && c <= '9') digit = c - '0';
    else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
    else return false;
    scalar = (scalar << 4) | digit;
  }
  if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return false;
  // Reject C0 control bytes from hex escapes except tab/LF/CR (named escapes
  // \\t/\\n/\\r remain allowed via the named-escape path).
  if (scalar < 0x20 && scalar != 0x09 && scalar != 0x0A && scalar != 0x0D) return false;
  if (scalar >= 0x7F && scalar <= 0x9F) return false;
  if (scalar < 0x80) {
    bytes[0] = static_cast<char>(scalar);
    length = 1;
    return true;
  }
  const unsigned tail = scalar < 0x800 ? 1 : scalar < 0x10000 ? 2 : 3;
  const unsigned prefix = tail == 1 ? 0xc0 : tail == 2 ? 0xe0 : 0xf0;
  length = tail + 1;
  bytes[0] = static_cast<char>(prefix | (scalar >> (6 * tail)));
  for (unsigned i = tail; i > 0; --i)
    bytes[tail - i + 1] = static_cast<char>(0x80 | ((scalar >> (6 * (i - 1))) & 0x3f));
  return true;
}

// Return the length of one well-formed UTF-8 scalar, or zero on invalid input.
template<typename StringT = std::string>
inline size_t utf8_scalar_size(const StringT &s, size_t pos) {
  if (pos >= s.size()) return 0;
  const auto lead = static_cast<unsigned char>(s[pos]);
  if (lead < 0x80) return 1;
  if (lead < 0xc2 || lead > 0xf4) return 0;
  const size_t len = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
  if (s.size() - pos < len) return 0;
  const auto second = static_cast<unsigned char>(s[pos + 1]);
  if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
      (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) return 0;
  for (size_t i = 1; i < len; ++i) {
    if ((static_cast<unsigned char>(s[pos + i]) & 0xc0) != 0x80) return 0;
  }
  return len;
}

// Bounded parser for HA Python-repr list attributes. Accepts quoted strings with
// escapes, enum members <Enum.X: 'value'> (stored as value), and empty/None/
// none/[] as empty success. Rejects malformed input and invalid UTF-8 without
// partial commit. Empty decoded items (including a bare None inside a list) are
// skipped rather than failing the whole list. Bounded to max_items items and
// max_item_bytes per item. Raw C0 control bytes are rejected except raw tab
// (0x09); escaped sequences such as \\n and \\t remain allowed.
//
// truncate: when true, a list with more than max_items items keeps the first
// max_items and ignores the rest (success); when false (default), excess items
// fail closed. Malformed input among the kept items always fails closed.
template<typename OutVec = std::vector<std::string>>
inline bool parse_ha_list(const std::string &value, OutVec &out,
                          size_t max_items = 15, size_t max_item_bytes = 256,
                          bool truncate = false) {
  using StrT = typename OutVec::value_type;
  out.clear();
  size_t first = value.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return true; // empty/whitespace
  size_t last = value.find_last_not_of(" \t\r\n");
  const size_t trimmed_len = last - first + 1;
  auto trimmed_eq = [&](const char *lit, size_t len) -> bool {
    return trimmed_len == len && value.compare(first, len, lit) == 0;
  };
  if (trimmed_eq("None", 4) || trimmed_eq("none", 4)) return true;
  if (value[first] != '[' || value[last] != ']') return false;
  // Parse in place over value: no whole-input copies.
  const size_t inner_begin = first + 1;
  const size_t inner_end = last; // index of ']'

  auto valid_utf8 = [](const auto &s) -> bool {
    size_t p = 0;
    while (p < s.size()) {
      size_t len = utf8_scalar_size(s, p);
      if (len == 0) return false;
      p += len;
    }
    return true;
  };

  auto parse_quoted = [&](size_t &idx, StrT &result) -> bool {
    if (idx >= inner_end || (value[idx] != '\'' && value[idx] != '"')) return false;
    char quote = value[idx];
    idx++;
    StrT decoded;
    while (idx < inner_end && value[idx] != quote) {
      char c = value[idx];
      char bytes[4];
      size_t length = 1;
      if (c == '\\') {
        idx++;
        if (idx >= inner_end) return false;
        char e = value[idx];
        if (e == 'x' || e == 'u' || e == 'U') {
          size_t digits = (e == 'x') ? 2 : (e == 'u') ? 4 : 8;
          idx++;
          if (!decode_ha_list_escape(value, idx, digits, bytes, length)) return false;
        } else {
          idx++;
          if (e == 'n') bytes[0] = '\n';
          else if (e == 'r') bytes[0] = '\r';
          else if (e == 't') bytes[0] = '\t';
          else if (e == '\\' || e == '\'' || e == '"') bytes[0] = e;
          else return false;
        }
      } else {
        size_t scalar_len = utf8_scalar_size(value, idx);
        if (scalar_len == 0 || idx + scalar_len > inner_end) return false;
        // Reject raw C0 control bytes (NUL, LF, CR, ...) inside quoted items,
        // except raw tab (0x09) which is allowed. Escaped sequences such as
        // \\n and \\t remain allowed via the escape path above.
        if (scalar_len == 1) {
          unsigned char b = static_cast<unsigned char>(value[idx]);
          if ((b < 0x20 && b != '\t') || (b >= 0x7F && b <= 0x9F)) return false;
        }
        for (size_t k = 0; k < scalar_len; ++k) bytes[k] = value[idx + k];
        length = scalar_len;
        idx += scalar_len;
      }
      if (decoded.size() + length > max_item_bytes) {
        if (truncate) {
          // Skip the rest of this quoted item and drop it (truncate mode).
          while (idx < inner_end && value[idx] != quote) {
            if (value[idx] == '\\') { idx++; if (idx < inner_end) idx++; }
            else {
              size_t sl = utf8_scalar_size(value, idx);
              idx += (sl == 0 || idx + sl > inner_end) ? 1 : sl;
            }
          }
          if (idx >= inner_end) return false;
          idx++; // consume closing quote
          result.clear();
          return true;
        }
        return false;
      }
      decoded.append(bytes, length);
    }
    if (idx >= inner_end) return false; // no closing quote
    idx++; // consume closing quote
    if (!valid_utf8(decoded)) return false;
    result = std::move(decoded);
    return true;
  };

  OutVec result;
  size_t i = inner_begin;
  auto skipws = [&]() {
    while (i < inner_end && (value[i] == ' ' || value[i] == '\t' ||
                             value[i] == '\r' || value[i] == '\n'))
      ++i;
  };

  skipws();
  if (i >= inner_end) {
    out = std::move(result);
    return true;
  }

  size_t item_count = 0;
  bool expect_item = true;
  while (i < inner_end) {
    skipws();
    if (i >= inner_end) break;
    if (truncate && item_count >= max_items) break;
    if (value[i] == ',') {
      if (expect_item) return false; // leading or doubled comma
      ++i;
      expect_item = true;
      continue;
    }
    if (!truncate && item_count >= max_items) return false;

    StrT item;
    if (value[i] == '<') {
      size_t colon = value.find(':', i);
      if (colon == std::string::npos || colon >= inner_end) return false;
      // No '>' or quote may appear before the colon.
      for (size_t k = i + 1; k < colon; ++k) {
        if (value[k] == '>' || value[k] == '\'' || value[k] == '"') return false;
      }
      size_t pf = i + 1;
      while (pf < colon && (value[pf] == ' ' || value[pf] == '\t' ||
                            value[pf] == '\r' || value[pf] == '\n')) ++pf;
      size_t pl = colon;
      while (pl > pf && (value[pl - 1] == ' ' || value[pl - 1] == '\t' ||
                         value[pl - 1] == '\r' || value[pl - 1] == '\n')) --pl;
      if (pf >= pl) return false;
      // validate prefix shape: [A-Za-z_][A-Za-z0-9_.]*
      char c0 = value[pf];
      if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) return false;
      for (size_t k = pf + 1; k < pl; ++k) {
        char c = value[k];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '.')) return false;
      }
      size_t i2 = colon + 1;
      while (i2 < inner_end && (value[i2] == ' ' || value[i2] == '\t' ||
                                value[i2] == '\r' || value[i2] == '\n'))
        ++i2;
      if (i2 >= inner_end) return false;
      StrT val;
      if (!parse_quoted(i2, val)) return false;
      while (i2 < inner_end && (value[i2] == ' ' || value[i2] == '\t' ||
                                value[i2] == '\r' || value[i2] == '\n'))
        ++i2;
      if (i2 >= inner_end || value[i2] != '>') return false;
      ++i2; // consume >
      i = i2;
      item = std::move(val);
    } else if (value[i] == '\'' || value[i] == '"') {
      StrT val;
      if (!parse_quoted(i, val)) return false;
      item = std::move(val);
    } else {
      // bare None/none token -> decodes to empty, skipped below
      if (inner_end - i >= 4 && value.compare(i, 4, "None") == 0) {
        size_t j = i + 4;
        if (j >= inner_end || value[j] == ',' || value[j] == ' ' ||
            value[j] == '\t' || value[j] == '\r' || value[j] == '\n') {
          i = j;
          item.clear();
        } else return false;
      } else if (inner_end - i >= 4 && value.compare(i, 4, "none") == 0) {
        size_t j = i + 4;
        if (j >= inner_end || value[j] == ',' || value[j] == ' ' ||
            value[j] == '\t' || value[j] == '\r' || value[j] == '\n') {
          i = j;
          item.clear();
        } else return false;
      } else {
        return false;
      }
    }

    if (!item.empty()) {
      ++item_count;
      result.push_back(std::move(item));
    }
    // Empty decoded items (including bare None inside a list) are skipped.
    expect_item = false;

    skipws();
    if (i >= inner_end) break;
    if (value[i] == ',') {
      ++i;
      expect_item = true;
      continue;
    }
    return false;
  }

  out = std::move(result);
  return true;
}

template<typename StringT = std::string>
inline bool str_to_percentage(const StringT &s, int &out) {
  return str_to_int(s, out) && out >= 0 && out <= 100;
}

template<typename StringT = std::string>
inline bool parse_timer_duration(const StringT &value, uint16_t &minutes, uint16_t &seconds,
                                 bool tft_editor = false) {
  std::string tmp(value);
  std::array<std::string, 3> parts;
  if (!split_fixed(':', tmp, parts)) return false;
  int hours, mins, secs;
  for (const auto &part : parts) {
    if (part.find_first_not_of("0123456789") != std::string::npos) return false;
  }
  if (!str_to_int(parts[0], hours) || !str_to_int(parts[1], mins) || !str_to_int(parts[2], secs) ||
      secs >= 60 || mins > UINT16_MAX || hours > (UINT16_MAX - mins) / 60) return false;
  // v4.3.3 sends total minutes with the literal "00:" prefix.
  if (mins >= 60 && !(tft_editor && parts[0] == "00")) return false;
  minutes = hours * 60 + mins;
  seconds = secs;
  return true;
}

#ifdef USE_PSRAM
template<typename T>
class PSRAMAllocator {
public:
  using value_type = T;
  PSRAMAllocator() = default;
  template<class U> PSRAMAllocator(const PSRAMAllocator<U>&) noexcept {}
  T* allocate(size_t n) {
    T* ptr = reinterpret_cast<T*>(
      heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (ptr == nullptr)
      ptr = reinterpret_cast<T*>(malloc(n * sizeof(T)));
    return ptr;
  }
  void deallocate(T* p, size_t) noexcept { heap_caps_free(p); }
  template<class U> bool operator==(const PSRAMAllocator<U>&) const noexcept { return true; }
  template<class U> bool operator!=(const PSRAMAllocator<U>&) const noexcept { return false; }
};
// Prefer PSRAM for attribute storage, falling back to internal RAM
using psram_string = std::basic_string<char, std::char_traits<char>, PSRAMAllocator<char>>;
template<typename T> using psram_vector = std::vector<T, PSRAMAllocator<T>>;
#else
using psram_string = std::string;
template<typename T> using psram_vector = std::vector<T>;
#endif

inline bool contains_value(const psram_vector<psram_string> &array, const char *value) {
  for (const auto &item : array) {
    if (item == value) return true;
  }
  return false;
}

// Redacts an entered PIN/code from the raw incoming TFT trace. Only the
// buttonPress2 event shape carries a typed code, as the 5th field of
// "event,buttonPress2,<id>,<type>,<value>" (the HMI builds exactly this:
// "event,buttonPress2," + entn + "," + <arm type> + "," + tCode). The code-
// bearing types are the alarm numpad (arm_home/arm_away/arm_night/arm_vacation/
// disarm) and the cardUnlock card; this mirrors the code-bearing subset of
// button_type in types.h (helpers.h cannot include it: types.h includes
// helpers.h), so keep the two in step. We require the leading "event," +
// "buttonPress2," so a field in some other command that merely happens to
// equal "disarm" is not redacted. The value is everything after the 4th comma,
// so a value containing commas cannot leak past the redaction. An empty value
// is left byte-for-byte unchanged.
inline std::string redact_incoming_pin(const std::string &message) {
  static constexpr const char *const code_types[] = {
      "arm_home", "arm_away", "arm_night", "arm_vacation", "disarm",
      "cardUnlock-unlock"};

  static const std::string prefix = "event,buttonPress2,";
  if (message.compare(0, prefix.size(), prefix) != 0) return message;

  const size_t third = find_nth_of(',', 3, message);
  const size_t fourth = find_nth_of(',', 4, message);
  if (third == std::string::npos || fourth == std::string::npos)
    return message;  // fewer than five fields: no value slot to redact

  const std::string button_type(message, third + 1, fourth - third - 1);
  bool is_code = false;
  for (const char *type : code_types) {
    if (button_type == type) { is_code = true; break; }
  }
  if (!is_code) return message;
  if (fourth + 1 >= message.size()) return message;  // empty value: nothing to hide

  return message.substr(0, fourth + 1) + "[redacted]";
}

} // namespace nspanel_lovelace
} // namespace esphome