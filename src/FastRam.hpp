// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
//
// Where a render's hot state lives. On the board the heap hands anything big
// to the PSRAM, whose cache every task shares; what is touched every sample is
// asked for in the internal RAM instead, and falls back when there is none.

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>
#include <utility>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

namespace wire {

inline void* fastAlloc(size_t bytes)
{
#ifdef ESP_PLATFORM
    return heap_caps_malloc_prefer(bytes, 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return std::malloc(bytes);
#endif
}

struct FastFree {
    template <class T>
    void operator()(T* p) const
    {
        if (!p) return;
        p->~T();
        std::free(p);
    }
};
template <class T>
using FastPtr = std::unique_ptr<T, FastFree>;

template <class T, class... A>
FastPtr<T> makeFast(A&&... a)
{
    void* m = fastAlloc(sizeof(T));
    return FastPtr<T>(m ? new (m) T(std::forward<A>(a)...) : nullptr);
}

} // namespace wire
