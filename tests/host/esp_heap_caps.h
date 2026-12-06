// Host-build stub for the ESP-IDF header that helpers.h includes.
// psram_available()/psram_used() and the PSRAMAllocator fakes (malloc/free)
// are the entry points exercised here; the helper tests do not call the
// former.
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <cstdlib>

// ESP-IDF values: bit 0 is MALLOC_CAP_EXEC, bit 2 is MALLOC_CAP_8BIT.
#define MALLOC_CAP_SPIRAM (1u << 10)
#define MALLOC_CAP_8BIT (1u << 2)

inline size_t heap_caps_get_total_size(uint32_t) { return 0; }
inline size_t heap_caps_get_free_size(uint32_t) { return 0; }

// Minimal test-only fakes so helpers.h's PSRAMAllocator can be exercised on
// the host when compiled with -DUSE_PSRAM. These are NOT a model of target
// PSRAM behaviour (no SPIRAM, no size limits); they only let the allocator's
// allocate/deallocate/copy/clear code paths run.
inline void *heap_caps_malloc(size_t size, uint32_t) { return std::malloc(size); }
inline void heap_caps_free(void *ptr) { std::free(ptr); }
