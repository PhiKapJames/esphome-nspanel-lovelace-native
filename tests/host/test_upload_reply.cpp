#include "upload_reply.h"
#include <cassert>
#include <cstdint>
#include <cstdio>

using namespace esphome::nspanel_lovelace;

static void feed(UploadReplyCollector &c, const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len; ++i) c.add(data[i]);
}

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
  assert(classify_upload_reply(resume, 4, 0, 10, UINT32_MAX, 1).status == UploadReplyStatus::INVALID);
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

  // Collector: fragmented valid ACK at caller-supplied boundary.
  {
    UploadReplyCollector c;
    const uint8_t msg[] = {0x05};
    feed(c, msg, 1);
    r = c.classify(100, 20, 200, 0);
    assert(r.status == UploadReplyStatus::ADVANCE && r.offset == 120);
  }

  // Collector: fragmented resume preserves embedded 0x05 and 0xFF payload bytes.
  {
    UploadReplyCollector c;
    const uint8_t msg[] = {0x08, 0x05, 0xFF, 0x34, 0x12};
    feed(c, msg, 2);
    feed(c, msg + 2, 1);
    feed(c, msg + 3, 2);
    r = c.classify(0, 10, UINT32_MAX, 1);
    assert(r.status == UploadReplyStatus::RESUME && r.offset == 0x1234FF05U);
  }

  // Collector: zero-offset resume advances by sent.
  {
    UploadReplyCollector c;
    const uint8_t msg[] = {0x08, 0, 0, 0, 0};
    for (size_t i = 0; i < 5; ++i) c.add(msg[i]);
    r = c.classify(100, 20, 200, 0);
    assert(r.status == UploadReplyStatus::ADVANCE && r.offset == 120);
  }

  // Collector: empty or incomplete candidate at finish fails closed.
  {
    UploadReplyCollector c;
    assert(c.classify(0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  }
  {
    UploadReplyCollector c;
    const uint8_t partial[] = {0x08, 0x78, 0x56};
    feed(c, partial, 3);
    assert(c.classify(0, 10, UINT32_MAX, 1).status == UploadReplyStatus::INVALID);
  }
  {
    UploadReplyCollector c;
    c.add(0x08);
    assert(c.classify(0, 10, UINT32_MAX, 1).status == UploadReplyStatus::INVALID);
  }

  // Collector: extra byte within candidate fails closed.
  {
    UploadReplyCollector c;
    const uint8_t msg[] = {0x05, 0x00};
    feed(c, msg, 2);
    assert(c.classify(0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  }
  {
    UploadReplyCollector c;
    const uint8_t msg[] = {0x08, 0, 0, 0, 0, 0};
    feed(c, msg, 6);
    assert(c.classify(0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  }

  // Collector: wrong opcode / non-reply first byte fails closed.
  {
    UploadReplyCollector c;
    c.add(0x09);
    assert(c.classify(0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  }
  {
    UploadReplyCollector c;
    c.add(0xFF);
    assert(c.classify(0, 10, 100, 1).status == UploadReplyStatus::INVALID);
  }

  puts("ok    upload reply");
}
