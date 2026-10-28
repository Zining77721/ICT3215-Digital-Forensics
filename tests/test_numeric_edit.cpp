#define UNICODE
#define _UNICODE
#include "../src/numeric_edit.h"
#include <iostream>
#include <stdexcept>

std::wstring clipboardFixture;
bool ReadFixture(HWND, std::wstring& text) { text = clipboardFixture; return true; }
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
std::wstring Text(HWND control) {
    wchar_t value[64]{};
    GetWindowTextW(control, value, 64);
    return value;
}
void SelectAll(HWND control) { SendMessageW(control, EM_SETSEL, 0, -1); }

int main() {
    // Actual hidden Win32 edit control; no physical disks or real clipboard access.
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&common);
    HWND control = CreateWindowExW(0, L"EDIT", L"64", ES_NUMBER | ES_AUTOHSCROLL,
                                  0, 0, 120, 24, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    try {
        Check(nthgui::AttachNumericEdit(control, ReadFixture), "attach numeric input");
        SendMessageW(control, EM_SETSEL, 2, 2);
        for (wchar_t c : std::wstring(L"abc.-+ ")) SendMessageW(control, WM_CHAR, c, 1);
        Check(Text(control) == L"64", "typed non-digits were accepted");
        SendMessageW(control, WM_CHAR, L'0', 1);
        Check(Text(control) == L"640", "digit typing failed");
        SendMessageW(control, WM_CHAR, VK_BACK, 1);
        Check(Text(control) == L"64", "backspace failed");
        SelectAll(control);
        for (const auto* bad : {L"512MB", L"1.5", L"-1", L" 64", L"64\r\n", L"\uff11\uff12", L"1000000"}) {
            clipboardFixture = bad;
            SendMessageW(control, WM_PASTE, 0, 0);
            Check(Text(control) == L"64", "non-numeric paste changed the value");
        }
        clipboardFixture = L"750";
        SendMessageW(control, WM_PASTE, 0, 0);
        Check(Text(control) == L"750", "numeric paste failed");
        SendMessageW(control, WM_UNDO, 0, 0);
        Check(Text(control) == L"64", "paste undo failed");
        SelectAll(control);
        clipboardFixture = L"100";
        SendMessageW(control, WM_CHAR, 0x16, 1);
        Check(Text(control) == L"100", "Ctrl+V path failed");
        SelectAll(control);
        SendMessageW(control, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"bad"));
        Check(Text(control) == L"100", "replacement bypassed numeric validation");
        SetWindowTextW(control, L"bad");
        Check(Text(control) == L"100", "set text bypassed numeric validation");
        SetWindowTextW(control, L"");
        Check(Text(control).empty(), "clearing the value was blocked");
        SetWindowTextW(control, L"131071");
        Check(Text(control) == L"131071", "maximum input value failed");
        SendMessageW(control, EM_SETSEL, 6, 6);
        clipboardFixture = L"2";
        SendMessageW(control, WM_PASTE, 0, 0);
        Check(Text(control) == L"131071", "oversized paste must not be silently truncated");
        DestroyWindow(control);
        std::cout << "ALL NUMERIC INPUT TESTS PASSED - typing, paste, Ctrl+V, undo, replacement and clearing\n";
        return 0;
    } catch (const std::exception& e) {
        if (control) DestroyWindow(control);
        std::cerr << e.what() << "\n";
        return 1;
    }
}
