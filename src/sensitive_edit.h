#pragma once
#include "sensitive_memory.h"

// Only for the multiline EDIT in our DS_LOCALEDIT dialog. Detach its active
// buffer before modifying it; EM_GETHANDLE forbids modifying an attached buffer.
// Windows owns the new empty buffer. We erase and release the detached one.
// EM_SETHANDLE also discards undo history, but Windows exposes no secure wipe
// operation for its private undo/rendering allocations.
inline bool WipeEditorBuffer(HWND edit) {
    const auto replacement = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, sizeof(wchar_t));
    if (!replacement) return false;
    const auto previous = reinterpret_cast<HLOCAL>(SendMessageW(edit, EM_GETHANDLE, 0, 0));
    if (!previous) { LocalFree(replacement); return false; }
    SendMessageW(edit, EM_SETHANDLE, reinterpret_cast<WPARAM>(replacement), 0);
    const auto bytes = LocalSize(previous);
    void* memory = LocalLock(previous);
    const bool wiped = memory && bytes;
    if (wiped) nthmem::WipeAllocation(memory, bytes);
    if (memory) LocalUnlock(previous);
    LocalFree(previous);
    return wiped;
}
