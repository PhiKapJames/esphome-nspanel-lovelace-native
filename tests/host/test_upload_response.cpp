#include "upload_response.h"
#include <cassert>
#include <cstdint>
#include <cstdio>

using namespace esphome::nspanel_lovelace;

int main() {
  UploadResponse r{206, "bytes 0-4095/5000", 1, "", 0, "\"v1\"", 1, 4096, 1};
  uint32_t total = 0;
  assert(validate_upload_response(r, 0, 4095, 0, "", total) && total == 5000);
  assert(validate_upload_response(r, 0, 4095, 5000, "\"v1\"", total));
  auto bad = r; bad.status = 200;
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.content_range_count = 2;
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.encoding_count = 2;
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.encoding = "gzip"; bad.encoding_count = 1;
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.etag_count = 2;
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.etag = "W/\"v1\"";
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  assert(!validate_upload_response(r, 0, 4095, 5000, "\"v2\"", total));
  assert(!validate_upload_response(r, 0, 4095, 5001, "\"v1\"", total));
  bad = r; bad.length_count = 2;
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.etag_count = 0; bad.etag.clear();
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.encoding = "identity"; bad.encoding_count = 1;
  assert(validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.content_range = "bytes 0-4095/4294967296";
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.length = 4095;
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.content_range = "bytes 1-4095/5000";
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.content_range = "bytes 0-4095/*";
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.content_range = "bytes 0-4095/134217729";
  assert(!validate_upload_response(bad, 0, 4095, 0, "", total));
  bad = r; bad.content_range = "bytes 0-4094/4095"; bad.length = 4095;
  assert(!validate_upload_response(bad, 0, 8191, 0, "", total));
  bad = r; bad.content_range = "bytes 0-4095/4096";
  assert(validate_upload_response(bad, 0, 8191, 0, "", total) && total == 4096);
  bad = r; bad.content_range = "bytes 4096-4999/5000"; bad.length = 904;
  assert(validate_upload_response(bad, 4096, 4999, 5000, "\"v1\"", total));
  total = 123;
  assert(!validate_upload_response(bad, 4096, 8191, 5000, "\"v1\"", total));
  assert(total == 123);
  assert(!validate_upload_response(bad, 4096, 4999, 5000, "", total));
  assert(total == 123);
  assert(!validate_upload_response(bad, 4096, 4999, 0, "", total));
  assert(!validate_upload_response(r, 0, 4095, 0, "\"v1\"", total));
  assert(!validate_upload_response(r, 0, 4095, 5000, "", total));
  auto missing = bad; missing.content_range_count = 0;
  assert(!validate_upload_response(missing, 4096, 4999, 5000, "\"v1\"", total));
  missing = bad; missing.length_count = 0;
  assert(!validate_upload_response(missing, 4096, 4999, 5000, "\"v1\"", total));
  missing = bad; missing.etag_count = 0; missing.etag.clear();
  assert(!validate_upload_response(missing, 4096, 4999, 5000, "\"v1\"", total));
  missing = r; missing.content_range = "bytes 0-3999/5000"; missing.length = 4000;
  assert(!validate_upload_response(missing, 0, 4095, 0, "", total));
  assert(total == 123);
  puts("ok    upload response validation");
}
