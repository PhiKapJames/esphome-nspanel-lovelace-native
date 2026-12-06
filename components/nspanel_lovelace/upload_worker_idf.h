#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)
#include "upload_worker.h"

namespace esphome {
namespace nspanel_lovelace {

// Boot-only, serialized initialization; the worker remains resident for firmware lifetime.
bool upload_worker_init();
SubmitStatus upload_worker_try_submit(const UploadRequest &request);
TakeStatus upload_worker_try_take(UploadResult &result);

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif
