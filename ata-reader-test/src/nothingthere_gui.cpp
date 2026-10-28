#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include "numeric_edit.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

namespace {

constexpr UINT kTaskComplete = WM_APP + 1;
constexpr UINT kWaitReconnect = WM_APP + 2;
constexpr int kAppIconResource = 101;

enum ControlId {
    ID_HEADER = 90,
    ID_DISK = 100,
    ID_SERIAL,
    ID_SIZE,
    ID_VAULT_PATH,
    ID_NEW_PATH,
    ID_LOCAL_FILE,
    ID_OUTPUT,
    ID_STATUS,
    ID_LIST_DISKS = 200,
    ID_ATA_TEST,
    ID_PLAN,
    ID_OFFLINE,
    ID_CREATE_HPA,
    ID_DESTROY,
    ID_NEW_VAULT,
    ID_VERIFY_VAULT,
    ID_MKDIR,
    ID_IMPORT,
    ID_EXPORT,
    ID_RENAME,
    ID_DELETE,
    ID_BROWSE_LOCAL,
    ID_CLEAR_LOG,
    ID_HELP,
    ID_OPEN_HIDDEN,
    ID_SAVE_AND_HIDE,
    ID_ONLINE,
    ID_SETUP_HELP,
    ID_PREVIEW_TEXT,
    ID_TABS,
    ID_EXPORT_ZIP,
};

enum class GuidedFlow {
    None,
    OpenHidden,
    SaveAndHide,
    CreateDirect,
    DestroyAndExtend,
};

struct GuidedState {
    GuidedFlow flow{GuidedFlow::None};
    int stage{};
    std::wstring disk;
    std::wstring serial;
    std::wstring size;
};

struct Task {
    HWND window{};
    std::wstring command;
    std::wstring display;
    std::string standardInput;
    bool parseVaultList{};
    bool refreshVault{};
    bool directSource{};
};

struct TaskResult {
    DWORD exitCode{1};
    std::wstring display;
    std::string output;
    bool parseVaultList{};
    bool refreshVault{};
    bool directSource{};
};

HINSTANCE g_instance{};
HFONT g_font{};
HFONT g_titleFont{};
HFONT g_buttonFont{};
HBRUSH g_headerBrush{};
HWND g_disk{};
HWND g_serial{};
HWND g_size{};
HWND g_sessionLabel{};
HWND g_vaultPath{};
HWND g_newPath{};
HWND g_localFile{};
HWND g_output{};
HWND g_status{};
HWND g_vaultList{};
HWND g_tooltip{};
HWND g_tabs{};
HWND g_locationLabel{};
bool g_busy{};
bool g_direct{};
bool g_closePending{};
bool g_reconnectPending{};
bool g_sessionStale{};
std::wstring g_directDisk, g_directSize, g_directSerial;
int g_currentTab{};
std::vector<HWND> g_actionButtons;
std::vector<HWND> g_pages;
GuidedState g_guided;

std::wstring GetText(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring value(static_cast<std::size_t>(length) + 1, L'\0');
    if (length) GetWindowTextW(control, value.data(), length + 1);
    value.resize(static_cast<std::size_t>(length));
    return value;
}

void SetText(HWND control, const std::wstring& value) {
    SetWindowTextW(control, value.c_str());
}

void FillBytesColumn(HWND list) {
    if (list && Header_GetItemCount(ListView_GetHeader(list)) == 3)
        ListView_SetColumnWidth(list, 2, LVSCW_AUTOSIZE_USEHEADER);
}

void ClearVaultUi() {
    if (g_vaultList) {
        ListView_DeleteAllItems(g_vaultList);
        FillBytesColumn(g_vaultList);
    }
    if (g_vaultPath) SetText(g_vaultPath, L"");
    if (g_newPath) SetText(g_newPath, L"");
    if (g_localFile) SetText(g_localFile, L"");
}

void SetDirectMode(bool active) {
    g_direct = active;
    if (active) {
        g_sessionStale = false;
        g_closePending = false;
        g_reconnectPending = false;
        g_directDisk = g_guided.disk;
        g_directSize = g_guided.size;
        g_directSerial = g_guided.serial;
        ClearVaultUi();
        SetText(g_sessionLabel, L"HPA files open - editing directly on Disk " + g_directDisk);
    } else {
        SetText(g_sessionLabel, L"No HPA files open");
    }
    EnableWindow(g_disk, !active && !g_busy && (!g_closePending || g_reconnectPending || g_sessionStale));
    EnableWindow(g_size, !active && !g_busy && !g_closePending && !g_sessionStale);
}

bool StartsNewConsoleRound(int id) {
    return id != ID_BROWSE_LOCAL && id != ID_HELP &&
           id != ID_SETUP_HELP && id != ID_CLEAR_LOG;
}

std::wstring Quote(const std::wstring& value) {
    std::wstring result = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t character : value) {
        if (character == L'\\') {
            ++backslashes;
        } else if (character == L'\"') {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(L'\"');
            backslashes = 0;
        } else {
            result.append(backslashes, L'\\');
            backslashes = 0;
            result.push_back(character);
        }
    }
    result.append(backslashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

std::wstring AppDirectory() {
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(nullptr, path.data(),
                                            static_cast<DWORD>(path.size()));
    std::wstring result(path.data(), length);
    const auto slash = result.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : result.substr(0, slash);
}

std::wstring ToolPath(const wchar_t* name) {
    return AppDirectory() + L"\\" + name;
}

std::wstring BuildCommand(const std::wstring& executable,
                          const std::vector<std::wstring>& arguments) {
    std::wstring command = Quote(executable);
    for (const auto& argument : arguments) {
        command.push_back(L' ');
        command += Quote(argument);
    }
    return command;
}

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                     static_cast<int>(text.size()), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (length == 0) {
        codePage = CP_ACP;
        flags = 0;
        length = MultiByteToWideChar(codePage, flags, text.data(),
                                     static_cast<int>(text.size()), nullptr, 0);
    }
    std::wstring result(static_cast<std::size_t>(std::max(0, length)), L'\0');
    if (length) {
        MultiByteToWideChar(codePage, flags, text.data(),
                            static_cast<int>(text.size()), result.data(), length);
    }
    return result;
}

std::string NarrowAscii(const std::wstring& text) {
    std::string result;
    result.reserve(text.size());
    for (wchar_t character : text)
        result.push_back(character <= 0x7f ? static_cast<char>(character) : '?');
    return result;
}

void AppendLog(const std::wstring& text) {
    const int length = GetWindowTextLengthW(g_output);
    SendMessageW(g_output, EM_SETSEL, length, length);
    std::wstring normalized = text;
    for (std::size_t pos = 0; (pos = normalized.find(L"\n", pos)) != std::wstring::npos;
         pos += 2) {
        if (pos == 0 || normalized[pos - 1] != L'\r') normalized.insert(pos++, 1, L'\r');
    }
    SendMessageW(g_output, EM_REPLACESEL, FALSE,
                 reinterpret_cast<LPARAM>(normalized.c_str()));
    SendMessageW(g_output, EM_SCROLLCARET, 0, 0);
}

void WriteAuditLog(const std::wstring& text) {
    const auto path = AppDirectory() + L"\\nothingthere-gui.log";
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t prefix[96]{};
    swprintf_s(prefix, L"\r\n[%04u-%02u-%02u %02u:%02u:%02u] ", time.wYear,
               time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);
    const std::wstring record = std::wstring(prefix) + text;
    const int bytesNeeded = WideCharToMultiByte(CP_UTF8, 0, record.data(),
                                                static_cast<int>(record.size()),
                                                nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(std::max(0, bytesNeeded)), '\0');
    if (bytesNeeded) {
        WideCharToMultiByte(CP_UTF8, 0, record.data(),
                            static_cast<int>(record.size()), utf8.data(), bytesNeeded,
                            nullptr, nullptr);
        DWORD written = 0;
        WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
    CloseHandle(file);
}

void SetBusy(bool busy, const wchar_t* status) {
    g_busy = busy;
    for (HWND button : g_actionButtons) EnableWindow(button, !busy);
    EnableWindow(g_disk, !busy && !g_direct && (!g_closePending || g_reconnectPending || g_sessionStale));
    EnableWindow(g_size, !busy && !g_direct && !g_closePending && !g_sessionStale);
    SetText(g_status, status);
}

DWORD WINAPI TaskThread(void* parameter) {
    std::unique_ptr<Task> task(static_cast<Task*>(parameter));
    auto result = std::make_unique<TaskResult>();
    result->display = task->display;
    result->parseVaultList = task->parseVaultList;
    result->refreshVault = task->refreshVault;
    result->directSource = task->directSource;

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE outputRead = nullptr;
    HANDLE outputWrite = nullptr;
    HANDLE inputRead = nullptr;
    HANDLE inputWrite = nullptr;
    if (!CreatePipe(&outputRead, &outputWrite, &security, 0) ||
        !SetHandleInformation(outputRead, HANDLE_FLAG_INHERIT, 0) ||
        !CreatePipe(&inputRead, &inputWrite, &security, 0) ||
        !SetHandleInformation(inputWrite, HANDLE_FLAG_INHERIT, 0)) {
        result->output = "Could not create process pipes.\r\n";
        PostMessageW(task->window, kTaskComplete, 0,
                     reinterpret_cast<LPARAM>(result.release()));
        return 0;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = outputWrite;
    startup.hStdError = outputWrite;
    startup.hStdInput = inputRead;
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutableCommand(task->command.begin(), task->command.end());
    mutableCommand.push_back(L'\0');
    const std::wstring workingDirectory = AppDirectory();
    const BOOL created = CreateProcessW(
        nullptr, mutableCommand.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
        nullptr, workingDirectory.c_str(), &startup, &process);
    CloseHandle(outputWrite);
    CloseHandle(inputRead);
    if (!created) {
        result->output = "Could not start command. Windows error " +
                         std::to_string(GetLastError()) + "\r\n";
        CloseHandle(outputRead);
        CloseHandle(inputWrite);
        PostMessageW(task->window, kTaskComplete, 0,
                     reinterpret_cast<LPARAM>(result.release()));
        return 0;
    }

    if (!task->standardInput.empty()) {
        DWORD written = 0;
        WriteFile(inputWrite, task->standardInput.data(),
                  static_cast<DWORD>(task->standardInput.size()), &written, nullptr);
    }
    CloseHandle(inputWrite);

    std::array<char, 4096> buffer{};
    DWORD read = 0;
    bool reconnectNoticeSent=false;
    while (ReadFile(outputRead, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &read, nullptr) && read != 0) {
        result->output.append(buffer.data(), read);
        if (!reconnectNoticeSent && task->display.rfind(L"Disk workflow:",0) == 0 &&
            result->output.find("\nNTH_WAIT_RECONNECT") != std::string::npos) {
            PostMessageW(task->window,kWaitReconnect,0,0);
            reconnectNoticeSent=true;
        }
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    GetExitCodeProcess(process.hProcess, &result->exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(outputRead);
    PostMessageW(task->window, kTaskComplete, 0,
                 reinterpret_cast<LPARAM>(result.release()));
    return 0;
}

void RunAsync(HWND window, const std::wstring& command,
              const std::wstring& display, const std::string& input = {},
              bool parseVaultList = false, bool refreshVault = false, bool directSource = false) {
    if (g_busy) return;
    AppendLog(L"\r\n> " + display + L"\r\n");
    WriteAuditLog(L"START " + display + L"\r\n");
    auto task = std::make_unique<Task>();
    task->window = window;
    task->command = command;
    task->display = display;
    task->standardInput = input;
    task->parseVaultList = parseVaultList;
    task->refreshVault = refreshVault;
    task->directSource = directSource;
    HANDLE thread = CreateThread(nullptr, 0, TaskThread, task.get(), 0, nullptr);
    if (!thread) {
        MessageBoxW(window, L"Could not start the background operation.",
                    L"NothingThere", MB_OK | MB_ICONERROR);
        return;
    }
    task.release();
    CloseHandle(thread);
    SetBusy(true, L"Operation running...");
}

HWND AddControl(HWND parent, const wchar_t* className, const wchar_t* text,
                DWORD style, int x, int y, int width, int height, int id = 0,
                DWORD extendedStyle = 0) {
    HWND control = CreateWindowExW(
        extendedStyle, className, text, WS_CHILD | WS_VISIBLE | style,
        x, y, width, height, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        g_instance, nullptr);
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    return control;
}

HWND AddButton(HWND parent, const wchar_t* text, int x, int y, int width,
               int id, bool dangerous = false) {
    HWND button = AddControl(parent, L"BUTTON", text,
                             WS_TABSTOP | BS_PUSHBUTTON | BS_FLAT, x, y, width, 32, id);
    if (dangerous) SetWindowLongPtrW(button, GWLP_USERDATA, 1);
    g_actionButtons.push_back(button);
    return button;
}

HWND AddTallButton(HWND parent, const wchar_t* text, int x, int y, int width,
                   int id, bool dangerous = false) {
    HWND button = AddControl(parent, L"BUTTON", text,
        WS_TABSTOP | BS_OWNERDRAW,
        x, y, width, 48, id);
    SetWindowLongPtrW(button, GWLP_USERDATA, dangerous ? 11 : 10);
    g_actionButtons.push_back(button);
    return button;
}

bool DrawActionButton(const DRAWITEMSTRUCT& draw) {
    if (draw.CtlType != ODT_BUTTON) return false;
    const LONG_PTR kind = GetWindowLongPtrW(draw.hwndItem, GWLP_USERDATA);
    if (kind != 10 && kind != 11) return false;
    const bool disabled = (draw.itemState & ODS_DISABLED) != 0;
    const bool pressed = (draw.itemState & ODS_SELECTED) != 0;
    COLORREF color = disabled ? RGB(145, 151, 158) :
        (kind == 11 ? RGB(151, 72, 58) : RGB(25, 108, 157));
    if (pressed && !disabled)
        color = kind == 11 ? RGB(120, 55, 45) : RGB(18, 82, 122);
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(draw.hDC, &draw.rcItem, brush);
    DeleteObject(brush);
    FrameRect(draw.hDC, &draw.rcItem,
              reinterpret_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
    std::array<wchar_t, 256> label{};
    GetWindowTextW(draw.hwndItem, label.data(), static_cast<int>(label.size()));
    SetBkMode(draw.hDC, TRANSPARENT);
    SetTextColor(draw.hDC, RGB(255, 255, 255));
    // Primary actions share one size and weight, including the longer Create label.
    HFONT previous = static_cast<HFONT>(SelectObject(draw.hDC, g_buttonFont));
    RECT textRect = draw.rcItem;
    InflateRect(&textRect, -8, -4);
    DrawTextW(draw.hDC, label.data(), -1, &textRect,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(draw.hDC, previous);
    if ((draw.itemState & ODS_FOCUS) != 0) {
        RECT focus = draw.rcItem;
        InflateRect(&focus, -4, -4);
        DrawFocusRect(draw.hDC, &focus);
    }
    return true;
}

void SizeTabHeaders() {
    if (!g_tabs) return;
    RECT bounds{};
    GetClientRect(g_tabs, &bounds);
    const int count = TabCtrl_GetItemCount(g_tabs);
    if (count > 0) {
        // Account for the native outer border, rather than hard-coding two 550px tabs.
        SendMessageW(g_tabs, TCM_SETITEMSIZE, 0,
                     MAKELPARAM((bounds.right - bounds.left - 4) / count, 36));
        InvalidateRect(g_tabs, nullptr, TRUE);
    }
}

bool DrawTabHeader(const DRAWITEMSTRUCT& draw) {
    if (draw.CtlType != ODT_TAB || draw.hwndItem != g_tabs) return false;
    const int count = TabCtrl_GetItemCount(g_tabs);
    if (count <= 0 || draw.itemID >= static_cast<UINT>(count)) return false;
    RECT bounds{};
    GetClientRect(g_tabs, &bounds);
    // Extend the coloured headers over native tab padding, including the right edge.
    RECT rect{bounds.right * static_cast<LONG>(draw.itemID) / count, 0,
              bounds.right * static_cast<LONG>(draw.itemID + 1) / count, 38};
    const bool selected = static_cast<int>(draw.itemID) == TabCtrl_GetCurSel(g_tabs);
    const int saved = SaveDC(draw.hDC);
    HBRUSH background = CreateSolidBrush(selected ? RGB(28, 55, 82) : RGB(228, 236, 243));
    FillRect(draw.hDC, &rect, background);
    DeleteObject(background);
    HBRUSH border = CreateSolidBrush(RGB(96, 118, 140));
    FrameRect(draw.hDC, &rect, border);
    if (draw.itemID > 0) {
        RECT divider{rect.left, rect.top, rect.left + 2, rect.bottom};
        FillRect(draw.hDC, &divider, border);
    }
    DeleteObject(border);
    if (selected) {
        RECT accent{rect.left, rect.bottom - 4, rect.right, rect.bottom};
        HBRUSH brush = CreateSolidBrush(RGB(25, 154, 211));
        FillRect(draw.hDC, &accent, brush);
        DeleteObject(brush);
    }
    std::array<wchar_t, 128> label{};
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = label.data();
    item.cchTextMax = static_cast<int>(label.size());
    TabCtrl_GetItem(g_tabs, draw.itemID, &item);
    SelectObject(draw.hDC, g_buttonFont);
    SetBkMode(draw.hDC, TRANSPARENT);
    SetTextColor(draw.hDC, selected ? RGB(255, 255, 255) : RGB(38, 60, 78));
    RECT text = rect;
    InflateRect(&text, -12, -5);
    DrawTextW(draw.hDC, label.data(), -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if ((draw.itemState & ODS_FOCUS) && GetFocus() == g_tabs) {
        RECT focus = rect;
        InflateRect(&focus, -5, -6);
        DrawFocusRect(draw.hDC, &focus);
    }
    RestoreDC(draw.hDC, saved);
    return true;
}

LRESULT CALLBACK TabSizingProcedure(HWND control, UINT message, WPARAM wParam,
                                    LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    const LRESULT result = DefSubclassProc(control, message, wParam, lParam);
    if (message == WM_SIZE) SizeTabHeaders();
    if (message == WM_NCDESTROY) RemoveWindowSubclass(control, TabSizingProcedure, id);
    return result;
}

LRESULT CALLBACK FileListSizingProcedure(HWND control, UINT message, WPARAM wParam,
                                         LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    const LRESULT result = DefSubclassProc(control, message, wParam, lParam);
    if (message == WM_SIZE) FillBytesColumn(control);
    if (message == WM_NOTIFY) {
        const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
        if (notification && notification->hwndFrom == ListView_GetHeader(control) &&
            (notification->code == HDN_ENDTRACKW || notification->code == HDN_ENDTRACKA))
            FillBytesColumn(control);
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(control, FileListSizingProcedure, id);
    return result;
}

void ShowTabPage(int index) {
    for (std::size_t page = 0; page < g_pages.size(); ++page)
        ShowWindow(g_pages[page], static_cast<int>(page) == index ? SW_SHOW : SW_HIDE);
}

LRESULT CALLBACK PageSubclassProcedure(HWND page, UINT message, WPARAM wParam,
                                       LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (message == WM_COMMAND || message == WM_NOTIFY || message == WM_DRAWITEM) {
        HWND tab = GetParent(page);
        HWND window = tab ? GetParent(tab) : nullptr;
        if (window) return SendMessageW(window, message, wParam, lParam);
    }
    return DefSubclassProc(page, message, wParam, lParam);
}

void AddTip(HWND control, const wchar_t* text) {
    if (!g_tooltip || !control) return;
    TOOLINFOW tip{sizeof(tip)};
    tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    tip.hwnd = GetParent(control);
    tip.uId = reinterpret_cast<UINT_PTR>(control);
    tip.lpszText = const_cast<wchar_t*>(text);
    SendMessageW(g_tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
}

bool IsUnsignedNumber(const std::wstring& value) {
    return !value.empty() && std::all_of(value.begin(), value.end(),
        [](wchar_t character) { return character >= L'0' && character <= L'9'; });
}

bool CaptureOpenVaultSize(const TaskResult& result, const std::wstring& output) {
    // Only the successful Open workflow may supply session bounds. In particular,
    // text file previews and list output must never change the active target.
    if (result.exitCode != 0 || result.display != L"Disk workflow: Open" ||
        g_guided.flow != GuidedFlow::OpenHidden || g_guided.stage != 1) return false;
    std::wistringstream lines(output);
    std::wstring line, size;
    const std::wstring prefix = L"NTH_VAULT_SIZE_MIB ";
    while (std::getline(lines, line)) {
        if (line.rfind(prefix, 0) != 0) continue;
        if (!size.empty()) return false;
        auto value = line.substr(prefix.size());
        if (!value.empty() && value.back() == L'\r') value.pop_back();
        if (!IsUnsignedNumber(value) || value.size() > 6) return false;
        const auto parsed = std::stoul(value);
        if (parsed < 1 || parsed > 131071) return false;
        size = std::to_wstring(parsed);
    }
    if (size.empty()) return false;
    g_guided.size = size;
    SetText(g_size, size);
    return true;
}

std::wstring FormatConsoleOutput(const TaskResult& result, const std::wstring& output) {
    const bool workflow = result.display.rfind(L"Disk workflow:", 0) == 0;
    const bool directFailure = result.directSource && result.exitCode != 0;
    if (!workflow && !directFailure) return output;
    // Keep protocol markers intact for session parsing and audit diagnostics.
    // Only format workflow-owned lines; file previews and user paths are data.
    std::wstring formatted;
    std::size_t begin = 0;
    const std::wstring sizePrefix = L"NTH_VAULT_SIZE_MIB ";
    while (begin < output.size()) {
        const auto end = output.find(L'\n', begin);
        auto line = output.substr(begin, end == std::wstring::npos ? end : end - begin);
        const bool carriageReturn = !line.empty() && line.back() == L'\r';
        if (carriageReturn) line.pop_back();
        if (workflow && line == L"NTH_VAULT_DESTROYED") line = L"HPA storage erased";
        else if (workflow && line.rfind(sizePrefix, 0) == 0)
            line = L"HPA size: " + line.substr(sizePrefix.size()) + L" MiB";
        else if (directFailure && line == L"NTH_DIRECT_SESSION_INVALID")
            line = L"HPA editing session ended — reopen HPA files before continuing.";
        formatted += line;
        if (carriageReturn) formatted += L'\r';
        if (end == std::wstring::npos) break;
        formatted += L'\n';
        begin = end + 1;
    }
    return formatted;
}

bool HasWorkflowMarker(const TaskResult& result, const std::wstring& output,
                       const std::wstring& marker) {
    if (result.display.rfind(L"Disk workflow:", 0) != 0) return false;
    std::wistringstream lines(output);
    std::wstring line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line == marker) return true;
    }
    return false;
}

bool DirectSessionWasLost(const TaskResult& result, const std::wstring& output) {
    if (!result.directSource || result.exitCode == 0) return false;
    // The direct store returns 2 only when opening/validating the source failed,
    // before its command runs. ZIP wraps that refusal in its own exit code.
    if (result.exitCode == 2) return true;
    std::wistringstream lines(output);
    std::wstring line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line == L"NTH_DIRECT_SESSION_INVALID") return true;
    }
    return false;
}

void EndStaleDirectSession() {
    g_sessionStale = true;
    SetDirectMode(false);
    ClearVaultUi();
    SetText(g_sessionLabel, L"HPA files closed — reopen required");
    SetText(g_locationLabel, L"Editing session no longer verified");
    SetText(g_status, L"Re-detect the disk number if reconnected, then use Open HPA files");
}

bool RequireDiskNumber(HWND window, std::wstring& disk) {
    disk = GetText(g_disk);
    if (IsUnsignedNumber(disk)) return true;
    MessageBoxW(window,
        L"Enter only the physical disk number, for example 2.\n\n"
        L"Use Detect disks and verify the model and size before continuing.",
        L"Valid disk number required", MB_OK | MB_ICONWARNING);
    SetFocus(g_disk);
    return false;
}

bool Require(HWND window, HWND control, const wchar_t* name,
             std::wstring& value) {
    value = GetText(control);
    if (!value.empty()) return true;
    std::wstring message = std::wstring(L"Enter or select ") + name + L" first.";
    MessageBoxW(window, message.c_str(), L"Missing value", MB_OK | MB_ICONWARNING);
    SetFocus(control);
    return false;
}

std::optional<std::wstring> ChooseFile(HWND window, bool save,
                                       const wchar_t* title,
                                       const wchar_t* filter,
                                       const wchar_t* defaultExtension = nullptr) {
    std::vector<wchar_t> path(32768);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrTitle = title;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrDefExt = defaultExtension;
    dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST |
                   (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const BOOL selected = save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    if (!selected) return std::nullopt;
    return std::wstring(path.data());
}

bool Confirm(HWND window, const wchar_t* title, const std::wstring& message) {
    return MessageBoxW(window, message.c_str(), title,
                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

void RunHardware(HWND window, const std::vector<std::wstring>& arguments,
                 const std::wstring& display, const std::string& input = {}) {
    const auto executable = ToolPath(L"nothingthere.exe");
    RunAsync(window, BuildCommand(executable, arguments), display, input);
}

void RunStore(HWND window, const std::vector<std::wstring>& arguments,
              const std::wstring& display, bool parseVaultList = false) {
    if (!g_direct || arguments.empty()) {
        MessageBoxW(window, L"Open HPA files or prepare HPA storage before managing files.",
                    L"No HPA files open", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::vector<std::wstring> actual{L"--disk", g_directDisk, L"--size-mib", g_directSize,
                                    L"--serial", g_directSerial};
    actual.insert(actual.end(), arguments.begin(), arguments.end());
    const auto& operation = arguments.front();
    const bool changesContents = operation == L"mkdir" || operation == L"put" ||
        operation == L"rename" || operation == L"delete";
    RunAsync(window, BuildCommand(ToolPath(L"nothingthere-store.exe"), actual),
             display, {}, parseVaultList, changesContents, true);
}

std::wstring OfflineCommand(const std::wstring& disk) {
    return L"powershell.exe -NoProfile -Command \"$ErrorActionPreference='Stop'; "
           L"Set-Disk -Number " + disk + L" -IsOffline $true; "
           L"Write-Output 'Disk is offline and ready for protected raw access.'\"";
}


void RunWorkflow(HWND window, const std::wstring& action, const std::wstring& disk,
                 const std::wstring& size, const std::wstring& serial) {
    // Process-scoped policy permits our locally built script without altering machine policy.
    std::vector<std::wstring> args{L"-NoProfile", L"-NonInteractive", L"-ExecutionPolicy", L"RemoteSigned", L"-File",
        ToolPath(L"disk_workflow.ps1"), L"-Action", action, L"-DiskNumber", disk,
        L"-AtaSerial", serial};
    if (action != L"Open") {
        args.push_back(L"-SizeMiB");
        args.push_back(size);
    }
    if (action != L"Plan") args.push_back(L"-Confirmed");
    if (action == L"Close" || action == L"Destroy") args.push_back(L"-WaitForReconnect");
    RunAsync(window, BuildCommand(L"powershell.exe", args), L"Disk workflow: " + action);
}

void ResetGuided() {
    g_guided = {};
}

void ContinueGuided(HWND window) {
    if (g_guided.flow == GuidedFlow::OpenHidden || g_guided.flow == GuidedFlow::CreateDirect) {
        if (g_guided.stage == 1) {
            SetDirectMode(true);
            g_guided.stage = 2;
            RunStore(window, {L"list"}, L"List HPA files", true);
        } else {
            ResetGuided();
            SetText(g_status, L"HPA files open");
            SetText(g_locationLabel, L"HPA storage exposed — disk offline");
        }
        return;
    }
    if (g_guided.flow == GuidedFlow::DestroyAndExtend) {
        g_sessionStale = false;
        SetDirectMode(false);
        ClearVaultUi();
        ResetGuided();
        SetText(g_status, L"HPA storage erased; native capacity restored and existing NTFS extended");
        SetText(g_locationLabel, L"No active HPA storage — erasure verified");
        return;
    }
    if (g_guided.flow == GuidedFlow::SaveAndHide) {
        g_sessionStale = false;
        g_closePending = false;
        g_reconnectPending = false;
        SetDirectMode(false);
        ClearVaultUi();
        ResetGuided();
        SetText(g_status, L"Persistent HPA configured - ATA and Windows capacity verified; NTFS online");
        SetText(g_locationLabel, L"HPA CONCEALED - ATA and Windows report the verified reduced capacity.");
        return;
    }
}

void CaptureAtaSerial(const std::wstring& output) {
    const auto identify = output.find(L"ATA IDENTIFY succeeded:");
    if (identify == std::wstring::npos) return;
    const auto serialLabel = output.find(L"serial:", identify);
    if (serialLabel == std::wstring::npos) return;
    auto begin = serialLabel + 7;
    while (begin < output.size() && (output[begin] == L' ' || output[begin] == L'\t')) ++begin;
    auto end = output.find_first_of(L"\r\n", begin);
    std::wstring serial = output.substr(begin, end == std::wstring::npos ?
                                        std::wstring::npos : end - begin);
    while (!serial.empty() && iswspace(serial.back())) serial.pop_back();
    if (!serial.empty()) SetText(g_serial, serial);
}

void CaptureWorkflowDiskNumber(const std::wstring& output) {
    // Only workflow output is passed here; file previews cannot retarget a disk.
    std::wistringstream lines(output);
    std::wstring line;
    while (std::getline(lines,line)) {
        const std::wstring prefix=L"NTH_DISK_NUMBER ";
        if (line.rfind(prefix,0) != 0) continue;
        auto number=line.substr(prefix.size());
        if (!number.empty() && number.back() == L'\r') number.pop_back();
        if (number.empty() || number.size()>2 || number.find_first_not_of(L"0123456789") != std::wstring::npos) continue;
        if (std::stoi(number)>63) continue;
        SetText(g_disk,number);
        g_directDisk=number;
        g_guided.disk=number;
    }
}

void UpdateModeStatus(const std::wstring& output) {
    if (output.find(L"HPA state: enabled") != std::wstring::npos) {
        SetText(g_locationLabel, output.find(L"WINDOWS CAPACITY NOT VERIFIED") != std::wstring::npos ?
            L"ATA HPA ACTIVE - Windows capacity differs; concealment is not verified." :
            L"ATA HPA active — persistence not verified");
    } else if (output.find(L"HPA state: disabled") != std::wstring::npos) {
        SetText(g_locationLabel, L"Native capacity exposed");
    }
}

void PopulateVaultList(const std::wstring& output) {
    const auto selectedPath = GetText(g_vaultPath);
    ListView_DeleteAllItems(g_vaultList);
    std::wistringstream lines(output);
    std::wstring line;
    int row = 0;
    while (std::getline(lines, line)) {
        if (line.rfind(L"DIR", 0) != 0 && line.rfind(L"FILE", 0) != 0) continue;
        std::wistringstream fields(line);
        std::wstring type;
        std::wstring size;
        std::wstring path;
        fields >> type >> size >> path;
        if (path.empty()) continue;
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.pszText = path.data();
        const int inserted = ListView_InsertItem(g_vaultList, &item);
        ListView_SetItemText(g_vaultList, inserted, 1, type.data());
        ListView_SetItemText(g_vaultList, inserted, 2, size.data());
        if (path == selectedPath) {
            ListView_SetItemState(g_vaultList, inserted, LVIS_SELECTED | LVIS_FOCUSED,
                                 LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(g_vaultList, inserted, FALSE);
        }
        ++row;
    }
    FillBytesColumn(g_vaultList);
}

void HandleCommand(HWND window, int id) {
    if (g_busy) return;
    if ((g_direct || g_closePending || g_sessionStale) && (id == ID_NEW_VAULT || (g_direct && id == ID_OPEN_HIDDEN) || id == ID_PLAN ||
        id == ID_CREATE_HPA || id == ID_ONLINE)) {
        MessageBoxW(window, L"Close & conceal the HPA before changing disk modes.",
                    L"Direct editing active", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (!g_direct && (id == ID_VERIFY_VAULT || id == ID_PREVIEW_TEXT || id == ID_MKDIR ||
        id == ID_IMPORT || id == ID_EXPORT || id == ID_EXPORT_ZIP || id == ID_RENAME || id == ID_DELETE || (id == ID_SAVE_AND_HIDE && !g_closePending && !g_sessionStale))) {
        MessageBoxW(window, L"Open HPA files or prepare HPA storage before managing its files.",
                    L"No HPA files open", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (StartsNewConsoleRound(id) && g_output) SetText(g_output, L"");
    std::wstring disk, serial, size, vaultPath, newPath, local;
    switch (id) {
        case ID_LIST_DISKS:
            RunHardware(window, {L"--list"}, L"List physical disks");
            break;
        case ID_ATA_TEST:
            if (RequireDiskNumber(window, disk))
                RunHardware(window, {L"--disk", disk}, L"Inspect ATA / HPA on PhysicalDrive" + disk);
            break;
        case ID_PLAN:
            if (RequireDiskNumber(window, disk) && Require(window, g_size, L"the HPA size", size) &&
                Require(window, g_serial, L"the ATA serial", serial))
                RunWorkflow(window, L"Plan", disk, size, serial);
            break;
        case ID_OFFLINE:
            if (RequireDiskNumber(window, disk))
                RunAsync(window, OfflineCommand(disk), L"Take PhysicalDrive" + disk + L" offline");
            break;
        case ID_ONLINE:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the original HPA size", size) && Confirm(window, L"Bring normal volume online",
                L"Refresh and verify Windows capacity before bringing the disk online? Use this recovery control only after concealing the HPA or erasing its storage."))
                RunWorkflow(window, L"Online", disk, size, serial);
            break;
        case ID_CREATE_HPA:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) && Confirm(window, L"Conceal HPA",
                L"Configure persistent concealment, preserving the saved boundary during later edit sessions. If needed, the app will cycle only this adapter's USB port and re-identify the disk. NTFS comes online only after Windows capacity verifies. Continue?")) {
                g_directDisk = disk; g_directSerial = serial; g_directSize = size;
                g_guided = {GuidedFlow::SaveAndHide, 1, disk, serial, size};
                RunWorkflow(window, L"Close", disk, size, serial);
            }
            break;
        case ID_DESTROY:
            if (RequireDiskNumber(window, disk) && Require(window, g_size, L"the original HPA size", size) &&
                Require(window, g_serial, L"the ATA serial", serial) && Confirm(window, L"Erase HPA storage and reclaim capacity",
                L"This permanently zeroes the selected HPA storage region, removes its saved HPA restriction, and extends NTFS after verification. If reconnection is needed, leave the app open: it waits up to 60 seconds and resumes automatically.\n\nA paused reclamation resumes with read-only zero verification, without another erase. Continue?")) {
                g_guided = {GuidedFlow::DestroyAndExtend, 1, disk, serial, size};
                RunWorkflow(window, L"Destroy", disk, size, serial);
            }
            break;
        case ID_BROWSE_LOCAL: {
            const auto selected = ChooseFile(window, false, L"Select file to import",
                L"All files\0*.*\0Text files (*.txt)\0*.txt\0");
            if (selected) SetText(g_localFile, *selected);
            break;
        }
        case ID_NEW_VAULT:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) && Confirm(window, L"Prepare HPA storage",
                L"NothingThere will check NTFS shrinkability, shrink the supported partition if needed, take the disk offline, and create a filesystem directly in its final sectors. Existing HPA storage must be erased first. Continue?")) {
                g_guided = {GuidedFlow::CreateDirect, 1, disk, serial, size};
                RunWorkflow(window, L"Create", disk, size, serial);
            }
            break;
        case ID_VERIFY_VAULT:
            RunStore(window, {L"verify"}, L"Verify stored files");
            break;
        case ID_PREVIEW_TEXT:
            if (Require(window, g_vaultPath, L"the selected file path", vaultPath))
                RunStore(window, {L"show", vaultPath}, L"View concealed text file " + vaultPath);
            break;
        case ID_MKDIR:
            if (Require(window, g_vaultPath, L"the new folder path", vaultPath))
                RunStore(window, {L"mkdir", vaultPath}, L"Create directory " + vaultPath);
            break;
        case ID_IMPORT:
            if (Require(window, g_localFile, L"the source file", local) &&
                Require(window, g_vaultPath, L"the destination HPA file path", vaultPath))
                RunStore(window, {L"put", local, vaultPath}, L"Import file to " + vaultPath);
            break;
        case ID_EXPORT:
            if (Require(window, g_vaultPath, L"the source HPA file path", vaultPath)) {
                const auto selected = ChooseFile(window, true, L"Export HPA file",
                    L"All files\0*.*\0Text files (*.txt)\0*.txt\0");
                if (selected) RunStore(window, {L"get", vaultPath, *selected}, L"Export " + vaultPath);
            }
            break;
        case ID_EXPORT_ZIP: {
            const auto selected = ChooseFile(window, true, L"Export all HPA files as ZIP",
                L"ZIP archives (*.zip)\0*.zip\0", L"zip");
            if (selected) {
                const std::vector<std::wstring> arguments{L"-NoProfile", L"-NonInteractive",
                    L"-ExecutionPolicy", L"RemoteSigned", L"-File", ToolPath(L"export_zip.ps1"),
                    L"-DiskNumber", g_directDisk, L"-SizeMiB", g_directSize, L"-AtaSerial", g_directSerial,
                    L"-OutputPath", *selected};
                RunAsync(window, BuildCommand(L"powershell.exe", arguments), L"Export all HPA files as ZIP", {}, false, false, true);
            }
            break;
        }
        case ID_RENAME:
            if (Require(window, g_vaultPath, L"the current HPA file path", vaultPath) &&
                Require(window, g_newPath, L"the new path", newPath))
                RunStore(window, {L"rename", vaultPath, newPath}, L"Rename " + vaultPath + L" to " + newPath);
            break;
        case ID_DELETE:
            if (Require(window, g_vaultPath, L"the HPA path", vaultPath) &&
                Confirm(window, L"Delete HPA entry", L"Delete " + vaultPath + L" from the HPA filesystem?"))
                RunStore(window, {L"delete", vaultPath}, L"Delete " + vaultPath);
            break;
        case ID_OPEN_HIDDEN:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial) &&
                Confirm(window, L"Open HPA files",
                L"The drive will go offline and native ATA capacity will be exposed temporarily. Saved persistent concealment is preserved. Edits use bounded ATA sector commands directly. Continue?")) {
                g_guided = {GuidedFlow::OpenHidden, 1, disk, serial, L""};
                RunWorkflow(window, L"Open", disk, L"", serial);
            }
            break;
        case ID_SAVE_AND_HIDE:
            if (g_reconnectPending || g_sessionStale) {
                if (!RequireDiskNumber(window, disk)) break;
                // A reconnect can change the number. The serial and size stay
                // pinned; the workflow checks the saved Windows identity too.
                g_directDisk = disk;
            }
            g_guided = {GuidedFlow::SaveAndHide, 1, g_directDisk, g_directSerial, g_directSize};
            RunWorkflow(window, L"Close", g_directDisk, g_directSize, g_directSerial);
            break;
        case ID_HELP:
            MessageBoxW(window,
                L"1. Detect the disk, enter its number, run Test ATA and choose a size.\n"
                L"2. Plan / shrink check reports whether NTFS can provide the required space.\n"
                L"3. Prepare HPA storage shrinks NTFS if needed and opens direct editing.\n"
                L"4. Import and manage files under HPA Storage. Changes are saved immediately and the list updates automatically.\n"
                L"5. Close & conceal HPA configures persistent concealment and tries an automatic USB port cycle if capacity is stale. If that cannot verify the drive, reconnect manually and retry. NTFS comes online only when Windows capacity verifies.\n"
                L"6. Open HPA files returns to editing; Destroy & reclaim erases HPA storage and extends NTFS.\n\n"
                L"Opening exposes capacity only for the current power session. Saved concealment should return on power loss; confirm this on your hardware. Keep the hpa-state JSON receipts with the app. Persistent changes can be limited to one per power cycle. No automatic crash recovery is provided.",
                L"NothingThere v0.4", MB_OK | MB_ICONINFORMATION);
            break;
        case ID_SETUP_HELP:
            MessageBoxW(window,
                L"Automatic resizing supports one healthy, unencrypted primary NTFS partition on an MBR USB disk. Windows determines the minimum shrinkable size.\n\n"
                L"RAW disks can hold HPA storage but have no NTFS volume to extend. GPT, dynamic, multi-partition, encrypted and system layouts are refused.\n\n"
                L"No formatting or conversion is performed. Failed workflows leave the verified disk offline; a successful shrink is not rolled back automatically.",
                L"Supported disk preparation", MB_OK | MB_ICONINFORMATION);
            break;
        case ID_CLEAR_LOG:
            SetText(g_output, L"");
            break;
        default:
            break;
    }
}


void CreateTaskInterface(HWND window) {
    g_font = CreateFontW(-17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_titleFont = CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_buttonFont = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_BALLOON, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, g_instance, nullptr);
    SendMessageW(g_tooltip, TTM_SETMAXTIPWIDTH, 0, 460);

    g_headerBrush = CreateSolidBrush(RGB(28, 55, 82));
    AddControl(window, L"STATIC", L"", SS_OWNERDRAW, 0, 0, 1220, 68, ID_HEADER);
    HWND title = AddControl(window, L"STATIC", L"NothingThere", SS_LEFT,
                            24, 14, 310, 42);
    SetWindowLongPtrW(title, GWLP_USERDATA, 2);
    SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(g_titleFont), TRUE);
    HWND help = AddButton(window, L"How it works", 1050, 18, 140, ID_HELP);

    AddControl(window, L"BUTTON", L"Disk && HPA Settings", BS_GROUPBOX,
               18, 78, 1180, 110);
    AddControl(window, L"STATIC", L"Disk number", SS_LEFT, 36, 108, 92, 20);
    g_disk = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        130, 104, 58, 27, ID_DISK);
    HWND detect = AddButton(window, L"1  Detect disks", 202, 101, 150, ID_LIST_DISKS);
    HWND test = AddButton(window, L"2  Test ATA", 364, 101, 135, ID_ATA_TEST);
    AddControl(window, L"STATIC", L"ATA serial (automatic)", SS_LEFT, 518, 108, 170, 20);
    g_serial = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP |
                          ES_READONLY, 690, 104, 305, 27, ID_SERIAL);
    AddControl(window, L"STATIC", L"HPA size", SS_LEFT, 1010, 108, 93, 20);
    g_size = AddControl(window, L"EDIT", L"64", WS_BORDER | ES_AUTOHSCROLL | ES_NUMBER | WS_TABSTOP,
                        1105, 104, 55, 27, ID_SIZE);
    if (!nthgui::AttachNumericEdit(g_size)) {
        SendMessageW(g_size, EM_SETREADONLY, TRUE, 0);
        EnableWindow(g_size, FALSE);
        MessageBoxW(window, L"Could not initialise numeric size input. Restart the application.",
                    L"Input control error", MB_OK | MB_ICONERROR);
    }
    AddControl(window, L"STATIC", L"MiB", SS_LEFT, 1163, 108, 30, 20);

    g_sessionLabel = AddControl(window, L"STATIC",
        L"No HPA files open", SS_LEFT,
        36, 151, 1125, 22);
    AddTip(detect, L"Lists physical disks. Match the reader name and capacity; never guess the disk number.");
    AddTip(test, L"Sends read-only ATA IDENTIFY and native-capacity queries. A PASS fills the ATA serial field.");
    AddTip(help, L"Explains where concealed bytes live, how to open them, and what File Explorer can see.");

    g_tabs = AddControl(window, WC_TABCONTROLW, L"",
        WS_TABSTOP | TCS_TABS | TCS_FIXEDWIDTH | TCS_OWNERDRAWFIXED,
        18, 198, 1180, 420, ID_TABS, WS_EX_CONTROLPARENT);
    SetWindowSubclass(g_tabs, TabSizingProcedure, 1, 0);
    const std::array<const wchar_t*, 2> tabNames{
        L"HPA Storage", L"Disk Tools"};
    for (int index = 0; index < static_cast<int>(tabNames.size()); ++index) {
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t*>(tabNames[static_cast<std::size_t>(index)]);
        TabCtrl_InsertItem(g_tabs, index, &item);
    }
    SizeTabHeaders();

    RECT pageRect{10, 42, 1168, 407};
    for (int index = 0; index < static_cast<int>(tabNames.size()); ++index) {
        HWND page = AddControl(g_tabs, L"STATIC", L"", SS_LEFT,
            pageRect.left, pageRect.top, pageRect.right - pageRect.left,
            pageRect.bottom - pageRect.top, 0, WS_EX_CONTROLPARENT);
        SetWindowSubclass(page, PageSubclassProcedure,
                          static_cast<UINT_PTR>(index + 1), 0);
        g_pages.push_back(page);
    }

    // HPA Storage contains preparation, editing and concealment in one place.
    HWND vault = g_pages[0];
    AddTallButton(vault, L"PREPARE HPA STORAGE", 25, 20, 330, ID_NEW_VAULT);
    AddTallButton(vault, L"OPEN HPA FILES", 370, 20, 225, ID_OPEN_HIDDEN);
    AddTallButton(vault, L"CLOSE && CONCEAL HPA", 610, 20, 285, ID_SAVE_AND_HIDE, true);
    AddTallButton(vault, L"VERIFY STORED FILES", 910, 20, 217, ID_VERIFY_VAULT);

    g_vaultList = AddControl(vault, WC_LISTVIEWW, L"",
        WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
        25, 82, 650, 238, 0);
    SetWindowSubclass(g_vaultList, FileListSizingProcedure, 1, 0);
    ListView_SetExtendedListViewStyle(g_vaultList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    column.pszText = const_cast<wchar_t*>(L"Hidden path");
    column.cx = 395;
    ListView_InsertColumn(g_vaultList, 0, &column);
    column.pszText = const_cast<wchar_t*>(L"Type");
    column.cx = 85;
    ListView_InsertColumn(g_vaultList, 1, &column);
    column.pszText = const_cast<wchar_t*>(L"Bytes");
    column.cx = 135;
    ListView_InsertColumn(g_vaultList, 2, &column);
    FillBytesColumn(g_vaultList);

    AddControl(vault, L"STATIC", L"Hidden path", SS_LEFT, 695, 85, 95, 20);
    g_vaultPath = AddControl(vault, L"EDIT", L"/documents/known.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 792, 81, 335, 27,
        ID_VAULT_PATH);
    AddControl(vault, L"STATIC", L"New path", SS_LEFT, 695, 120, 95, 20);
    g_newPath = AddControl(vault, L"EDIT", L"/documents/renamed.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 792, 116, 335, 27,
        ID_NEW_PATH);
    AddControl(vault, L"STATIC", L"Source file", SS_LEFT, 695, 155, 95, 20);
    g_localFile = AddControl(vault, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 792, 151, 215, 27,
        ID_LOCAL_FILE);
    AddButton(vault, L"Browse…", 1017, 148, 110, ID_BROWSE_LOCAL);

    AddButton(vault, L"View selected .txt", 695, 189, 432, ID_PREVIEW_TEXT);
    AddButton(vault, L"Create folder", 695, 225, 135, ID_MKDIR);
    AddButton(vault, L"Import / replace", 840, 225, 137, ID_IMPORT);
    AddButton(vault, L"Export copy", 987, 225, 140, ID_EXPORT);
    HWND exportZip = AddButton(vault, L"Export all as ZIP", 695, 269, 432, ID_EXPORT_ZIP);
    AddTip(exportZip, L"Exports all current files and folders, including empty folders, to one compressed ZIP archive.");
    AddButton(vault, L"Rename", 25, 330, 150, ID_RENAME);
    AddButton(vault, L"Delete", 185, 330, 150, ID_DELETE, true);

    // Disk Tools contains capacity planning and recovery controls.
    HWND advanced = g_pages[1];
    AddControl(advanced, L"BUTTON", L"Capacity planning", BS_GROUPBOX,
               25, 15, 1103, 68);
    HWND plan = AddButton(advanced, L"Plan / shrink check", 45, 38, 260, ID_PLAN);

    AddControl(advanced, L"BUTTON", L"Recovery", BS_GROUPBOX,
               25, 100, 1103, 70);
    AddButton(advanced, L"Take offline", 45, 125, 165, ID_OFFLINE);
    AddButton(advanced, L"Bring online", 225, 125, 165, ID_ONLINE);
    HWND conceal = AddButton(advanced, L"Conceal HPA", 405, 125, 175, ID_CREATE_HPA, true);
    HWND destroy = AddButton(advanced, L"Destroy && reclaim", 595, 125, 240, ID_DESTROY, true);
    HWND prepHelp = AddButton(advanced, L"NTFS help", 850, 125, 247, ID_SETUP_HELP);
    AddTip(plan, L"Checks native capacity, supported layout and NTFS shrinkability without resizing the partition.");
    AddTip(conceal, L"Verifies stored files, enables the HPA, refreshes Windows capacity and brings NTFS online only after verification.");
    AddTip(destroy, L"Exposes and zeroes HPA storage, verifies every byte, then extends the existing supported NTFS partition.");
    AddTip(prepHelp, L"Explains how the visible NTFS partition is prepared after the HPA is active.");

    ShowTabPage(0);

    g_locationLabel = AddControl(window, L"STATIC",
        L"No active HPA storage",
        SS_LEFT, 24, 621, 1165, 22);

    AddControl(window, L"BUTTON", L"Console", BS_GROUPBOX,
               18, 646, 1180, 252);
    HWND clear = AddButton(window, L"Clear", 1070, 666, 105, ID_CLEAR_LOG);
    g_output = AddControl(window, L"EDIT",
        L"",
        WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        36, 700, 1140, 178, ID_OUTPUT);
    AddTip(clear, L"Clears only this on-screen console. nothingthere-gui.log is preserved.");
    g_status = AddControl(window, L"STATIC",
        L"Ready", SS_LEFT,
        22, 910, 1160, 25, ID_STATUS);
}

LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam,
                                 LPARAM lParam) {
    switch (message) {
        case WM_CREATE:
            CreateTaskInterface(window);
            return 0;
        case WM_DRAWITEM: {
            const auto* draw = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (draw && DrawActionButton(*draw)) return TRUE;
            if (draw && DrawTabHeader(*draw)) return TRUE;
            if (draw && draw->CtlID == ID_HEADER) {
                FillRect(draw->hDC, &draw->rcItem, g_headerBrush);
                return TRUE;
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }
        case WM_CTLCOLORSTATIC: {
            HWND control = reinterpret_cast<HWND>(lParam);
            if (GetWindowLongPtrW(control, GWLP_USERDATA) == 2) {
                HDC dc = reinterpret_cast<HDC>(wParam);
                SetTextColor(dc, RGB(255, 255, 255));
                SetBkColor(dc, RGB(28, 55, 82));
                return reinterpret_cast<LRESULT>(g_headerBrush);
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }
        case WM_COMMAND:
            if (HIWORD(wParam) == BN_CLICKED) {
                HandleCommand(window, LOWORD(wParam));
            }
            return 0;
        case WM_NOTIFY: {
            const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
            if (notification && notification->hwndFrom == g_tabs &&
                notification->code == TCN_SELCHANGE) {
                const int selectedTab = TabCtrl_GetCurSel(g_tabs);
                if (g_currentTab == 0 && selectedTab != 0) {
                    SetText(g_output, L"");
                    SetText(g_vaultPath, L"");
                    SetText(g_newPath, L"");
                    SetText(g_localFile, L"");
                }
                g_currentTab = selectedTab;
                ShowTabPage(selectedTab);
                InvalidateRect(g_tabs, nullptr, TRUE);
            } else if (notification && notification->hwndFrom == g_vaultList &&
                (notification->code == NM_CLICK || notification->code == NM_DBLCLK)) {
                const int selected = ListView_GetNextItem(g_vaultList, -1, LVNI_SELECTED);
                if (selected >= 0) {
                    std::array<wchar_t, 512> path{};
                    ListView_GetItemText(g_vaultList, selected, 0, path.data(),
                                         static_cast<int>(path.size()));
                    SetText(g_vaultPath, path.data());
                }
            }
            return 0;
        }
        case kWaitReconnect:
            if (g_guided.flow == GuidedFlow::DestroyAndExtend) {
                g_sessionStale=false;
                g_closePending=false;
                SetDirectMode(false);
                ClearVaultUi();
            }
            SetText(g_sessionLabel,L"Waiting for drive power reconnection - the current operation will resume automatically");
            SetText(g_locationLabel,L"RECONNECT DRIVE POWER NOW - adapter refresh failed; waiting up to 60 seconds to resume automatically.");
            SetText(g_status,L"Disconnect drive power, then reconnect. Leave the app open; do not run Destroy again.");
            AppendLog(L"\r\nRECONNECT DRIVE POWER NOW. Waiting up to 60 seconds; the current operation resumes automatically after verification.\r\n");
            MessageBeep(MB_ICONEXCLAMATION);
            return 0;
        case kTaskComplete: {
            std::unique_ptr<TaskResult> result(
                reinterpret_cast<TaskResult*>(lParam));
            std::wstring output = Utf8ToWide(result->output);
            if (result->exitCode == 0 && g_guided.flow == GuidedFlow::OpenHidden &&
                g_guided.stage == 1 && !CaptureOpenVaultSize(*result, output)) {
                result->exitCode = 1;
                output += L"\r\nOpen did not return a verified HPA size. File access was not started.\r\n";
            }
            if (g_guided.flow == GuidedFlow::SaveAndHide || g_guided.flow == GuidedFlow::DestroyAndExtend)
                CaptureWorkflowDiskNumber(output);
            if (HasWorkflowMarker(*result, output, L"NTH_VAULT_DESTROYED")) {
                g_sessionStale = false;
                // Extension can fail after erasure. Do not retain a now-invalid direct session.
                g_closePending = false;
                g_reconnectPending = false;
                SetDirectMode(false);
                ClearVaultUi();
            }
            // An active direct session is pinned to its original disk identity.
            // A reconnected/replaced device must not silently retarget later actions.
            if (result->exitCode == 0 && !g_direct && !g_closePending && !g_sessionStale) CaptureAtaSerial(output);
            if (result->exitCode == 0 && !g_direct) UpdateModeStatus(output);
            if (result->parseVaultList && result->exitCode == 0)
                PopulateVaultList(output);
            if (result->parseVaultList && result->exitCode != 0 && g_vaultList)
                ListView_DeleteAllItems(g_vaultList);
            AppendLog(FormatConsoleOutput(*result, output));
            const std::wstring conclusion = L"\r\n[exit code " +
                std::to_wstring(result->exitCode) + L"]\r\n";
            AppendLog(conclusion);
            WriteAuditLog(result->display + L"\r\n" +
                (result->display.find(L"View concealed text file") != std::wstring::npos ?
                 L"Text preview omitted from audit log.\r\n" : output) + conclusion);
            SetBusy(false, result->exitCode == 0 ? L"Completed successfully" :
                                                   L"Operation failed — inspect output");
            if (result->exitCode == 0 &&
                result->display.find(L"View concealed text file") != std::wstring::npos) {
                SetText(g_status,
                    L"Text content displayed below — CRC-32 was verified before preview");
            }
            if (result->exitCode != 0) {
                const bool sessionLost = DirectSessionWasLost(*result, output);
                const bool reconnect = output.find(L"NTH_RECONNECT_REQUIRED") != std::wstring::npos;
                if (sessionLost) {
                    EndStaleDirectSession();
                } else if (g_guided.flow == GuidedFlow::SaveAndHide) {
                    // SET MAX may have succeeded even though Windows verification failed.
                    // Do not keep a direct-edit session open against concealed sectors.
                    g_closePending = true;
                    g_reconnectPending = reconnect || output.find(L"persistent SET MAX per power cycle") != std::wstring::npos;
                    SetDirectMode(false);
                    ClearVaultUi();
                    SetText(g_sessionLabel, reconnect ? L"Persistent setting accepted - reconnect drive power, re-detect disk number, then retry Close & conceal HPA" :
                        L"Close incomplete - retry Close & conceal HPA, or Open HPA files to inspect");
                    SetText(g_locationLabel, reconnect ? L"RECONNECT REQUIRED - persistent command accepted; Windows capacity not yet verified. Disk offline." :
                        L"CONCEALMENT NOT VERIFIED - disk left offline where identity was verified. See results below.");
                    SetText(g_status, reconnect ? L"Reconnect the drive, check its disk number, then retry Close & conceal HPA" :
                        L"Close incomplete - inspect the output before proceeding");
                } else if (g_guided.flow == GuidedFlow::DestroyAndExtend &&
                    output.find(L"NTH_RECLAIM_PENDING") != std::wstring::npos) {
                    SetText(g_sessionLabel,L"Reclamation paused - Destroy & reclaim resumes with read-only checks, without another erase");
                    SetText(g_locationLabel,L"RECLAMATION PENDING - the operation is no longer waiting. Reconnect if instructed, then resume Destroy & reclaim.");
                    SetText(g_status,L"Reclamation paused - inspect the output; a retry resumes verification and extension");
                }
                ResetGuided();
                MessageBoxW(window, sessionLost ? L"The direct editing session is no longer valid. The source operation was not started.\n\nIf the drive reconnected, use Detect disks to check its current number, then select Open HPA files and retry. Do not recreate HPA storage." :
                    reconnect ? L"The persistent capacity setting was accepted, but the adapter still reports the old size. The disk was left offline.\n\nDisconnect the drive from power, reconnect it, use Detect disks to check its current number, and retry the same operation. Do not recreate HPA storage." :
                    L"The operation did not complete successfully. Inspect the output panel before continuing.",
                            L"NothingThere", MB_OK | MB_ICONWARNING);
            } else if (g_guided.flow != GuidedFlow::None) {
                ContinueGuided(window);
            } else if (result->refreshVault) {
                // Keep refresh inside the serial task chain: no timer, polling or
                // overlapping disk access, and never refresh after a failed change.
                RunStore(window, {L"list"}, L"Update HPA file list", true);
            }
            return 0;
        }
        case WM_CLOSE:
            if (g_busy) {
                MessageBoxW(window, L"Wait for the current operation to finish before closing.",
                            L"NothingThere", MB_OK | MB_ICONINFORMATION);
                return 0;
            }
            if (g_sessionStale && !g_closePending && !Confirm(window, L"Editing session no longer valid",
                L"The drive state was not verified. Exit without changing it? Reopen HPA files or use Close & conceal HPA to verify concealment.")) return 0;
            if (g_closePending && !Confirm(window, L"Concealment not verified",
                L"Windows capacity was not verified. Exit and leave the disk offline? You can retry Close & conceal HPA or open HPA files first.")) return 0;
            if (g_direct && !Confirm(window, L"HPA storage is still exposed",
                L"Direct edits are saved, but HPA storage has not been concealed. Exit and leave the disk offline? Use Close & conceal HPA to conceal it first.")) return 0;
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            if (g_font) DeleteObject(g_font);
            if (g_titleFont) DeleteObject(g_titleFont);
            if (g_buttonFont) DeleteObject(g_buttonFont);
            if (g_headerBrush) DeleteObject(g_headerBrush);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window, message, wParam, lParam);
    }
}

bool IsAdministrator() {
    BOOL member = FALSE;
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID administrators = nullptr;
    if (AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0,
                                 &administrators)) {
        CheckTokenMembership(nullptr, administrators, &member);
        FreeSid(administrators);
    }
    return member != FALSE;
}

} // namespace

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE,
                      _In_ LPWSTR, _In_ int showCommand) {
    g_instance = instance;
    INITCOMMONCONTROLSEX controls{sizeof(controls),
                                  ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = WindowProcedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(kAppIconResource));
    windowClass.hIconSm = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(kAppIconResource), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR));
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    windowClass.lpszClassName = L"NothingThereGuiWindow";
    if (!RegisterClassExW(&windowClass)) return 1;

    HWND window = CreateWindowExW(
        0, windowClass.lpszClassName,
        L"NothingThere v0.4",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 1235, 985, nullptr, nullptr, instance, nullptr);
    if (!window) return 2;
    ShowWindow(window, showCommand);
    UpdateWindow(window);

    if (!IsAdministrator()) {
        MessageBoxW(window,
            L"Direct disk operations require Administrator access. Restart the application using Run as administrator.",
            L"Administrator access required for hardware", MB_OK | MB_ICONWARNING);
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}
