#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)
#include "upload_worker_idf.h"
#include "upload_http_idf.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"

namespace esphome {
namespace nspanel_lovelace {
namespace {

struct UploadWorkerIdfHooks {
  static SemaphoreHandle_t mutex;
  static TaskHandle_t task;
  static bool mutex_init() { mutex = xSemaphoreCreateMutex(); return mutex != nullptr; }
  static void mutex_deinit() { vSemaphoreDelete(mutex); mutex = nullptr; }
  static bool mutex_try_lock() { return xSemaphoreTake(mutex, 0) == pdTRUE; }
  static void mutex_lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  static void mutex_unlock() { xSemaphoreGive(mutex); }
  static uint64_t now() { return static_cast<uint64_t>(esp_timer_get_time()) / 1000; }
  static void notify() { xTaskNotifyGive(task); }
  static void notify_wait(std::optional<uint64_t> ms) {
    TickType_t ticks = portMAX_DELAY;
    if (ms) {
      const uint64_t max = static_cast<uint64_t>(portMAX_DELAY) - 1;
      const uint64_t seconds = *ms / 1000;
      const uint64_t remainder = *ms % 1000;
      if (seconds > max / configTICK_RATE_HZ) {
        ticks = static_cast<TickType_t>(max);
      } else {
        const uint64_t whole = seconds * configTICK_RATE_HZ;
        const uint64_t part = (remainder * static_cast<uint64_t>(configTICK_RATE_HZ) + 999) / 1000;
        ticks = static_cast<TickType_t>(part > max - whole ? max : whole + part);
      }
    }
    ulTaskNotifyTake(pdTRUE, ticks);
  }
  static bool create_task(void (*entry)(void *), void *arg) {
    return xTaskCreate(entry, "tft_upload", 8192, arg, 1, &task) == pdPASS;
  }
  static bool fetch(const UploadRequest &req, uint8_t *buf, size_t cap, uint32_t &total, uint32_t &length,
                    std::string &etag) {
    UploadBlock block{};
    if (!fetch_upload_block(req.url, req.start, req.end, req.expected_total, req.pin, buf, cap, block)) return false;
    total = block.total;
    length = block.length;
    etag = std::move(block.etag);
    return true;
  }
};
SemaphoreHandle_t UploadWorkerIdfHooks::mutex = nullptr;
TaskHandle_t UploadWorkerIdfHooks::task = nullptr;
UploadWorker<UploadWorkerIdfHooks> worker;
}  // namespace

bool upload_worker_init() { return start_worker(worker); }
SubmitStatus upload_worker_try_submit(const UploadRequest &request) { return worker.try_submit(request); }
TakeStatus upload_worker_try_take(UploadResult &result) { return worker.try_take(result); }

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif
