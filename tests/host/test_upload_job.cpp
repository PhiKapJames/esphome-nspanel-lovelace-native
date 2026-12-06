#include "upload_job.h"
#include <cassert>
#include <cstdio>

using namespace esphome::nspanel_lovelace;

int main() {
  UploadJob job;
  assert(job.start(100, 10));
  assert(!job.start(101, 10));
  job.worker_finished(105);
  assert(!job.start(106, 10));
  assert(job.consume(109));
  assert(!job.consume(109));
  assert(job.start(110, 10));
  assert(!job.consume(120));
  assert(!job.start(121, 10));
  job.worker_finished(122);
  assert(!job.consume(122));
  assert(job.start(123, 10));
  job.worker_finished(133);
  assert(!job.consume(133));
  assert(job.start(134, 10));
  job.worker_finished(135);
  assert(!job.consume(144));
  assert(job.start(145, 10));
  job.start_failed();
  assert(job.start(146, 10));
  job.worker_finished(200);
  assert(job.start(201, 10));
  UploadJob replacement;
  assert(replacement.start(1000, 10));
  replacement.worker_finished(1001);
  assert(!replacement.start(1009, 10));
  assert(replacement.start(1010, 10));
  assert(!replacement.consume(1010));
  replacement.worker_finished(1011);
  assert(replacement.consume(1011));
  assert(!replacement.consume(1011));
  puts("ok    upload job lifecycle");
}
