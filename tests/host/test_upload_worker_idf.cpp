#include <cassert>
#include <cstdint>
#include "upload_worker_idf.cpp"

using namespace esphome::nspanel_lovelace;
static bool mutex_ok = false, task_ok = false;
static int deleted = 0, notified = 0;
static TickType_t taken = 0, waited = 0;
SemaphoreHandle_t xSemaphoreCreateMutex() { return mutex_ok ? reinterpret_cast<void *>(1) : nullptr; }
void vSemaphoreDelete(SemaphoreHandle_t) { ++deleted; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t t) { taken = t; return pdTRUE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t) { return pdTRUE; }
BaseType_t xTaskCreate(void (*)(void *), const char *, uint32_t, void *, unsigned, TaskHandle_t *out) {
  if (!task_ok) return 0;
  *out = reinterpret_cast<void *>(2); return pdPASS;
}
void xTaskNotifyGive(TaskHandle_t) { ++notified; }
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t t) { assert(clear == pdTRUE); waited = t; return 0; }
int64_t esp_timer_get_time() { return 1234567; }
namespace esphome { namespace nspanel_lovelace {
bool fetch_upload_block(const std::string &, uint32_t, uint32_t, uint32_t, const std::string &, uint8_t *, size_t, UploadBlock &b) {
  b = {4096, 1, "\"tag\""}; return true;
}
} }
int main() {
  assert(!upload_worker_init());
  mutex_ok = true;
  assert(!upload_worker_init());
  assert(deleted == 1);
  task_ok = true;
  assert(upload_worker_init());
  assert(!upload_worker_init());
  assert(UploadWorkerIdfHooks::now() == 1234);
  UploadWorkerIdfHooks::mutex_try_lock(); assert(taken == 0);
  UploadWorkerIdfHooks::mutex_lock(); assert(taken == portMAX_DELAY);
  UploadWorkerIdfHooks::notify_wait(std::nullopt); assert(waited == portMAX_DELAY);
  UploadWorkerIdfHooks::notify_wait(0); assert(waited == 0);
  UploadWorkerIdfHooks::notify_wait(1); assert(waited == 1);
  UploadWorkerIdfHooks::notify_wait(10); assert(waited == 1);
  UploadWorkerIdfHooks::notify_wait(11); assert(waited == 2);
  UploadWorkerIdfHooks::notify_wait(UINT64_MAX); assert(waited == portMAX_DELAY - 1);
  UploadRequest req; req.url = "x"; req.end = 0; req.timeout = 100;
  assert(upload_worker_try_submit(req) == SubmitStatus::ACCEPTED);
  assert(notified == 1);
  UploadResult result;
  assert(upload_worker_try_take(result) == TakeStatus::NONE);
  uint8_t buf[1]; uint32_t total = 0, length = 0; std::string tag;
  assert(UploadWorkerIdfHooks::fetch(req, buf, 1, total, length, tag));
  assert(total == 4096 && length == 1 && tag == "\"tag\"");
}
