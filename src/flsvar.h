// A per-thread variable without a TLS section. mxbsecure's plugin maps a locked animate.dlo from
// memory, where `thread_local` has no storage, so Animate and its ThorVG keep per-thread values in
// a fiber-local slot instead. Freed when its thread ends.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

template <typename T>
class FlsVar {
    DWORD slot = FlsAlloc([](void* p) { delete static_cast<T*>(p); });

public:
    T& get() {
        T* p = static_cast<T*>(FlsGetValue(slot));
        if (!p) FlsSetValue(slot, p = new T());
        return *p;
    }
};
