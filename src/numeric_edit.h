#pragma once
#include <windows.h>
#include <commctrl.h>
#include <string>

namespace nthgui {

inline bool DigitsOrEmpty(const wchar_t* text) {
    if (!text) return true;
    for (; *text; ++text) if (*text < L'0' || *text > L'9') return false;
    return true;
}

using PasteReader = bool (*)(HWND, std::wstring&);

inline bool ReadClipboardText(HWND owner, std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    const HANDLE data = GetClipboardData(CF_UNICODETEXT);
    const auto* value = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr;
    if (value) {
        text = value;
        GlobalUnlock(data);
    }
    CloseClipboard();
    return value != nullptr;
}

inline LRESULT CALLBACK NumericEditProcedure(HWND control, UINT message, WPARAM wParam,
                                             LPARAM lParam, UINT_PTR id, DWORD_PTR context) {
    switch (message) {
        case WM_CHAR:
        case WM_IME_CHAR:
            if (wParam == 0x16) { // Ctrl+V follows the same validation as menu paste.
                SendMessageW(control, WM_PASTE, 0, 0);
                return 0;
            }
            if (wParam >= 0x20 && wParam != 0x7f && (wParam < L'0' || wParam > L'9'))
                return 0;
            break;
        case WM_KEYDOWN:
            if (wParam == VK_INSERT && (GetKeyState(VK_SHIFT) & 0x8000)) {
                SendMessageW(control, WM_PASTE, 0, 0);
                return 0;
            }
            break;
        case WM_PASTE: {
            std::wstring text;
            const auto reader = context ? reinterpret_cast<PasteReader>(context) : ReadClipboardText;
            if (reader(control, text) && DigitsOrEmpty(text.c_str()))
                SendMessageW(control, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.c_str()));
            return 0;
        }
        case WM_SETTEXT:
        case EM_REPLACESEL: {
            if (!DigitsOrEmpty(reinterpret_cast<const wchar_t*>(lParam))) return 0;
            const auto* text = reinterpret_cast<const wchar_t*>(lParam);
            const auto length = text ? std::char_traits<wchar_t>::length(text) : 0;
            if (length > 6) return 0;
            if (message == EM_REPLACESEL) {
                DWORD first = 0, last = 0;
                SendMessageW(control, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
                if (GetWindowTextLengthW(control) - (last - first) + length > 6) return 0;
            }
            break;
        }
        case WM_NCDESTROY:
            RemoveWindowSubclass(control, NumericEditProcedure, id);
            break;
    }
    return DefSubclassProc(control, message, wParam, lParam);
}

inline bool AttachNumericEdit(HWND control, PasteReader reader = nullptr) {
    if (!control || !SetWindowSubclass(control, NumericEditProcedure, 1,
                                       reinterpret_cast<DWORD_PTR>(reader))) return false;
    SendMessageW(control, EM_SETLIMITTEXT, 6, 0);
    return true;
}

} // namespace nthgui
