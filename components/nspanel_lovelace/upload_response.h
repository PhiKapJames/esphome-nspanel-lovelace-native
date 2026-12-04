#pragma once

#include <cstdint>
#include <string>

namespace esphome {
namespace nspanel_lovelace {

struct UploadResponse {
  int status;
  std::string content_range;
  unsigned content_range_count;
  std::string encoding;
  unsigned encoding_count;
  std::string etag;
  unsigned etag_count;
  uint32_t length;
  unsigned length_count;
};

inline bool upload_strong_etag(const std::string &tag) {
  if (tag.size() < 2 || tag.front() != '"' || tag.back() != '"') return false;
  for (size_t i = 1; i + 1 < tag.size(); ++i) {
    unsigned char c = tag[i];
    if (c < 0x21 || c == 0x22 || c == 0x7f) return false;
  }
  return true;
}

inline bool upload_range_number(const std::string &s, size_t &pos, uint32_t &value) {
  if (pos == s.size() || s[pos] < '0' || s[pos] > '9') return false;
  uint32_t n = 0;
  while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
    unsigned digit = s[pos++] - '0';
    if (n > (UINT32_MAX - digit) / 10) return false;
    n = n * 10 + digit;
  }
  value = n;
  return true;
}

// The first request has start and expected_total zero and an empty pin; only it may
// be clipped at EOF. Follow-ups require a known total, a matching strong pin and
// an exact inclusive end; the caller must cap that end using the pinned total.
// total is written only on success.
inline bool validate_upload_response(const UploadResponse &r, uint32_t expected_start, uint32_t expected_end,
                                     uint32_t expected_total, const std::string &pinned_etag, uint32_t &total) {
  const bool first = expected_total == 0 && expected_start == 0 && pinned_etag.empty();
  if (r.status != 206 || r.content_range_count != 1 || r.length_count != 1 || r.encoding_count > 1 ||
      r.etag_count != 1 || !upload_strong_etag(r.etag) ||
      (!first && (expected_total == 0 || !upload_strong_etag(pinned_etag) || pinned_etag != r.etag)) ||
      (r.encoding_count == 0 ? !r.encoding.empty() : r.encoding != "identity") ||
      expected_end < expected_start) return false;

  const auto &s = r.content_range;
  if (s.compare(0, 6, "bytes ") != 0) return false;
  size_t pos = 6;
  uint32_t start, end, size;
  if (!upload_range_number(s, pos, start) || pos == s.size() || s[pos++] != '-' ||
      !upload_range_number(s, pos, end) || pos == s.size() || s[pos++] != '/' ||
      !upload_range_number(s, pos, size) || pos != s.size()) return false;
  if (size < 4096 || size > 134217728 || (expected_total != 0 && size != expected_total) ||
      start != expected_start || end < start || end >= size ||
      end != (first && expected_end >= size ? size - 1 : expected_end) || r.length != end - start + 1) return false;
  total = size;
  return true;
}

}  // namespace nspanel_lovelace
}  // namespace esphome
