#include "upload_reply.h"
#include <cassert>
#include <cstdint>
#include <cstdio>

using namespace esphome::nspanel_lovelace;

int main() {
  const uint8_t ack[] = {0x05};
  const uint8_t zero[] = {0x08, 0, 0, 0, 0};
  const uint8_t resume[] = {0x08, 0x78, 0x56, 0x34, 0x80};
  const uint8_t extra[] = {0x05, 0};
  const uint8_t unknown[] = {0x09};
  auto r = classify_upload_reply(ack, 1, 100, 20, 120, 0);
  assert(r.status == UploadReplyStatus::ADVANCE && r.offset == 120);
  r = classify_upload_reply(zero, 5, 100, 20, 200, 0);
  assert(r.status == UploadReplyStatus::ADVANCE && r.offset == 120);
  r = classify_upload_reply(resume, 5, 0, 10, UINT32_MAX, 1);
  assert(r.status == UploadReplyStatus::RESUME && r.offset == 0x80345678U);
  assert(classify_upload_reply(resume, 5, 0, 10, UINT32_MAX, 0).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(resume, 5, 0, 10, 0x80345678U, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(resume, 5, 0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(resume, 4, 0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(extra, 2, 0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(unknown, 1, 0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(nullptr, 0, 0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(nullptr, 1, 0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(ack, 1, 100, 1, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(ack, 1, 101, 1, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(ack, 1, 0, 0, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(ack, 1, 90, 11, 100, 1).status == UploadReplyStatus::INVALID);
  assert(classify_upload_reply(ack, 1, UINT32_MAX - 1, 3, UINT32_MAX, 1).status == UploadReplyStatus::INVALID);
  const uint8_t trailing[] = {0x08, 0, 0, 0, 0, 0};
  assert(classify_upload_reply(trailing, 6, 0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  puts("ok    upload reply");
}
