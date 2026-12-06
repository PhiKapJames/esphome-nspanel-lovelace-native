#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace esphome {
namespace nspanel_lovelace {

struct UploadBlock {
  uint32_t total;
  uint32_t length;
  std::string etag;
};

// On failure the buffer may be partially overwritten; block is unchanged.
bool fetch_upload_block(const std::string &url, uint32_t start, uint32_t end, uint32_t expected_total,
                        const std::string &pin, uint8_t *buffer, size_t capacity, UploadBlock &block);

}  // namespace nspanel_lovelace
}  // namespace esphome
