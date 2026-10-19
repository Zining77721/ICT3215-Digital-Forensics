#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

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
constexpr int kAppIconResource = 101;

enum ControlId {
    ID_HEADER = 90,
    ID_DISK = 100,
    ID_SERIAL,
    ID_SIZE,
    ID_IMAGE,
    ID_VAULT_PATH,
    ID_NEW_PATH,
    ID_LOCAL_FILE,
    ID_OUTPUT,
    ID_STATUS,
    ID_LIST_DISKS = 200,
    ID_ATA_TEST,
    ID_PLAN,
    ID_OFFLINE,
    ID_WRITE_IMAGE,
    ID_CREATE_HPA,
    ID_RESTORE,
    ID_READ_IMAGE,
    ID_DESTROY,
    ID_BROWSE_IMAGE,
    ID_NEW_VAULT,
    ID_LIST_VAULT,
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
    ID_SHOW_NORMAL,
    ID_ONLINE,
    ID_SETUP_HELP,
    ID_PREPARE_HIDE,
    ID_PREVIEW_TEXT,
    ID_VERIFY_AND_OPEN,
    ID_EXPOSE_EXISTING,
    ID_TABS,
};

enum class GuidedFlow {
    None,
    PrepareAndHide,
    OpenHidden,
    SaveAndHide,
    VerifyAndOpen,
    ExposeExisting,
};

struct GuidedState {
    GuidedFlow flow{GuidedFlow::None};
    int stage{};
    std::wstring disk;
    std::wstring serial;
    std::wstring size;
    std::wstring image;
};

struct Task {
    HWND window{};
    std::wstring command;
    std::wstring display;
    std::string standardInput;
    bool parseVaultList{};
};

struct TaskResult {
    DWORD exitCode{1};
    std::wstring display;
    std::string output;
    bool parseVaultList{};
};

HINSTANCE g_instance{};
HFONT g_font{};
HFONT g_titleFont{};
HFONT g_headingFont{};
HBRUSH g_headerBrush{};
HWND g_disk{};
HWND g_serial{};
HWND g_size{};
HWND g_image{};
HWND g_vaultPath{};
HWND g_newPath{};
HWND g_localFile{};
HWND g_output{};
HWND g_status{};
HWND g_vaultList{};
HWND g_tooltip{};
HWND g_tabs{};
HWND g_modeLabel{};
HWND g_nextAction{};
HWND g_locationLabel{};
bool g_busy{};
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

void ClearVaultUi(bool clearWorkingCopy) {
    if (g_vaultList) ListView_DeleteAllItems(g_vaultList);
    if (g_vaultPath) SetText(g_vaultPath, L"");
    if (g_newPath) SetText(g_newPath, L"");
    if (g_localFile) SetText(g_localFile, L"");
    if (clearWorkingCopy && g_image) SetText(g_image, L"");
}

bool StartsNewConsoleRound(int id) {
    return id != ID_BROWSE_IMAGE && id != ID_BROWSE_LOCAL &&
           id != ID_HELP && id != ID_SETUP_HELP && id != ID_CLEAR_LOG;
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
    SetText(g_status, status);
}

DWORD WINAPI TaskThread(void* parameter) {
    std::unique_ptr<Task> task(static_cast<Task*>(parameter));
    auto result = std::make_unique<TaskResult>();
    result->display = task->display;
    result->parseVaultList = task->parseVaultList;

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
    while (ReadFile(outputRead, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &read, nullptr) && read != 0) {
        result->output.append(buffer.data(), read);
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
              bool parseVaultList = false) {
    if (g_busy) return;
    AppendLog(L"\r\n> " + display + L"\r\n");
    WriteAuditLog(L"START " + display + L"\r\n");
    auto task = std::make_unique<Task>();
    task->window = window;
    task->command = command;
    task->display = display;
    task->standardInput = input;
    task->parseVaultList = parseVaultList;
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
    // Keep short primary actions visually prominent, but use the normal UI font
    // for longer labels so their full meaning remains visible at 100% scaling.
    const HFONT buttonFont = wcslen(label.data()) > 28 ? g_font : g_headingFont;
    HFONT previous = static_cast<HFONT>(SelectObject(draw.hDC, buttonFont));
    RECT textRect = draw.rcItem;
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
    const auto executable = ToolPath(L"nothingthere-store.exe");
    RunAsync(window, BuildCommand(executable, arguments), display, {}, parseVaultList);
}

std::wstring OfflineCommand(const std::wstring& disk) {
    return L"powershell.exe -NoProfile -Command \"$ErrorActionPreference='Stop'; "
           L"Set-Disk -Number " + disk + L" -IsOffline $true; "
           L"Write-Output 'Disk is offline and ready for protected raw access.'\"";
}

std::wstring OnlineAndOpenCommand(const std::wstring& disk) {
    return L"powershell.exe -NoProfile -Command \"$ErrorActionPreference='Stop'; "
           L"Set-Disk -Number " + disk + L" -IsOffline $false; "
           L"$letter = Get-Partition -DiskNumber " + disk +
           L" | Get-Volume | Where-Object DriveLetter | Select-Object -First 1 -ExpandProperty DriveLetter; "
           L"if ($letter) { Start-Process explorer.exe ($letter + ':\\'); "
           L"Write-Output ('Normal disk is online at ' + $letter + ':\\') } "
           L"else { Write-Output 'Disk is online, but it has no Windows volume or drive letter.' }\"";
}

void ResetGuided() {
    g_guided = {};
}

void ContinueGuided(HWND window, const std::wstring& previousOutput) {
    if (g_guided.flow == GuidedFlow::PrepareAndHide) {
        if (g_guided.stage == 1) {
            g_guided.stage = 2;
            RunHardware(window,
                {L"--plan-hpa", L"--disk", g_guided.disk,
                 L"--size-mib", g_guided.size},
                L"Setup step 2/5: validate the HPA boundary (read-only)");
        } else if (g_guided.stage == 2) {
            g_guided.stage = 3;
            RunAsync(window, OfflineCommand(g_guided.disk),
                     L"Setup step 3/5: take the disk offline");
        } else if (g_guided.stage == 3) {
            g_guided.stage = 4;
            const std::wstring phrase = L"WRITE HPA IMAGE PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--write-hpa-image", L"--disk", g_guided.disk,
                 L"--image", g_guided.image, L"--serial", g_guided.serial},
                L"Setup step 4/5: write, flush, and verify the vault",
                NarrowAscii(phrase) + "\r\n");
        } else if (g_guided.stage == 4) {
            g_guided.stage = 5;
            const std::wstring phrase = L"CREATE HPA PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--create-hpa", L"--disk", g_guided.disk,
                 L"--size-mib", g_guided.size, L"--serial", g_guided.serial},
                L"Setup step 5/5: conceal the vault with an HPA",
                NarrowAscii(phrase) + "\r\n");
        } else {
            ResetGuided();
            SetText(g_status, L"Vault concealed — verify the state, then prepare or open the normal disk");
            SetText(g_modeLabel, L"CURRENT MODE: HPA CONCEALED");
            SetText(g_nextAction,
                L"Go to Normal Disk. Verify the HPA and open File Explorer. On the first run, create the visible NTFS volume there.");
            SetText(g_locationLabel,
                L"FILES ARE NOW HIDDEN IN THE HPA — stored in the final physical sectors, outside Windows' reported capacity.");
            MessageBoxW(window,
                L"The safety plan passed, the vault was written and read back byte-for-byte, and ATA IDENTIFY verified the reduced capacity.\n\n"
                L"The vault is now in the disk's final HPA sectors. It has no drive letter and is not browsable in File Explorer.",
                L"Vault hidden successfully", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }

    if (g_guided.flow == GuidedFlow::VerifyAndOpen) {
        if (g_guided.stage == 1) {
            if (previousOutput.find(L"HPA state: enabled") == std::wstring::npos) {
                ResetGuided();
                SetText(g_status, L"Normal disk not opened — HPA is not confirmed as enabled");
                MessageBoxW(window,
                    L"NothingThere did not find 'HPA state: enabled' in the ATA result. The normal disk was not brought online.\n\n"
                    L"Conceal the vault first, then try again.",
                    L"HPA is not concealed", MB_OK | MB_ICONWARNING);
                return;
            }
            g_guided.stage = 2;
            RunAsync(window, OnlineAndOpenCommand(g_guided.disk),
                     L"Normal-disk step 2/2: bring NTFS online and open File Explorer");
        } else {
            ResetGuided();
            SetText(g_status, L"Normal disk online — hidden vault remains outside visible capacity");
            SetText(g_locationLabel,
                L"FILES REMAIN HIDDEN IN THE HPA — File Explorer can see only the separate visible NTFS partition.");
        }
        return;
    }

    if (g_guided.flow == GuidedFlow::ExposeExisting) {
        if (g_guided.stage == 1) {
            if (previousOutput.find(L"HPA state: enabled") == std::wstring::npos) {
                ResetGuided();
                SetText(g_status, L"No active HPA was confirmed; nothing was exposed");
                MessageBoxW(window,
                    L"The read-only ATA inspection did not report 'HPA state: enabled'.\n\n"
                    L"NothingThere left the disk unchanged. Review the live console before proceeding.",
                    L"No active HPA confirmed", MB_OK | MB_ICONWARNING);
                return;
            }
            g_guided.stage = 2;
            RunAsync(window, OfflineCommand(g_guided.disk),
                     L"Expose step 2/4: take the disk offline");
        } else if (g_guided.stage == 2) {
            g_guided.stage = 3;
            const std::wstring phrase = L"RESTORE NATIVE PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--restore-native", L"--disk", g_guided.disk,
                 L"--serial", g_guided.serial},
                L"Expose step 3/4: restore native capacity without erasing sectors",
                NarrowAscii(phrase) + "\r\n");
        } else if (g_guided.stage == 3) {
            g_guided.stage = 4;
            RunHardware(window, {L"--disk", g_guided.disk},
                        L"Expose step 4/4: verify that the HPA is disabled");
        } else {
            const bool disabled =
                previousOutput.find(L"HPA state: disabled") != std::wstring::npos;
            ResetGuided();
            if (!disabled) {
                SetText(g_status, L"Exposure could not be verified — keep the disk offline");
                MessageBoxW(window,
                    L"Native capacity was not verified. Keep the disk offline and inspect the console.",
                    L"Exposure inconclusive", MB_OK | MB_ICONWARNING);
                return;
            }
            SetText(g_status, L"Existing HPA exposed and verified — disk remains offline");
            SetText(g_modeLabel, L"CURRENT MODE: NATIVE CAPACITY EXPOSED / DISK OFFLINE");
            SetText(g_locationLabel,
                L"HPA RANGE EXPOSED — hidden sectors were not erased; keep the disk offline, then recover or overwrite the vault.");
            MessageBoxW(window,
                L"The existing HPA was detected, the disk was taken offline, native capacity was restored, and ATA verified that the HPA is disabled.\n\n"
                L"The hidden sectors were not erased. Recover them, or return to Setup & hide to replace the vault.",
                L"Existing HPA exposed", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }

    if (g_guided.flow == GuidedFlow::OpenHidden) {
        if (g_guided.stage == 1) {
            g_guided.stage = 2;
            const std::wstring phrase = L"RESTORE NATIVE PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--restore-native", L"--disk", g_guided.disk,
                 L"--serial", g_guided.serial},
                L"Guided step 2/5: expose the hidden range",
                NarrowAscii(phrase) + "\r\n");
        } else if (g_guided.stage == 2) {
            g_guided.stage = 3;
            RunHardware(window,
                {L"--read-hpa-image", L"--disk", g_guided.disk,
                 L"--image", g_guided.image, L"--size-mib", g_guided.size,
                 L"--serial", g_guided.serial},
                L"Guided step 3/5: read the HPA into a working vault");
        } else if (g_guided.stage == 3) {
            g_guided.stage = 4;
            RunStore(window, {L"verify", g_guided.image},
                     L"Guided step 4/5: verify the recovered vault");
        } else if (g_guided.stage == 4) {
            g_guided.stage = 5;
            RunStore(window, {L"list", g_guided.image},
                     L"Guided step 5/5: display concealed files", true);
        } else {
            ResetGuided();
            SetText(g_status, L"Hidden vault is open — import, export, rename or delete files below");
            SetText(g_modeLabel, L"CURRENT MODE: HIDDEN VAULT OPEN");
            SetText(g_nextAction,
                L"Edit or export files on the Hidden vault tab. When finished, use Save changes & return to normal disk.");
            SetText(g_locationLabel,
                L"VAULT OPEN IN A LOCAL WORKING COPY — the recovered .nth path is shown above; the normal NTFS disk is offline.");
            MessageBoxW(window,
                L"The HPA was exposed, copied into a verified working vault, and its files are now listed.\n\n"
                L"Make changes in the Vault files section. When finished, click “Save changes && return to normal disk”.",
                L"Hidden vault opened", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }

    if (g_guided.flow == GuidedFlow::SaveAndHide) {
        if (g_guided.stage == 1) {
            g_guided.stage = 2;
            const std::wstring phrase = L"WRITE HPA IMAGE PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--write-hpa-image", L"--disk", g_guided.disk,
                 L"--image", g_guided.image, L"--serial", g_guided.serial},
                L"Guided step 2/4: write and verify the updated vault",
                NarrowAscii(phrase) + "\r\n");
        } else if (g_guided.stage == 2) {
            g_guided.stage = 3;
            const std::wstring phrase = L"CREATE HPA PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--create-hpa", L"--disk", g_guided.disk,
                 L"--size-mib", g_guided.size, L"--serial", g_guided.serial},
                L"Guided step 3/4: conceal the vault with an HPA",
                NarrowAscii(phrase) + "\r\n");
        } else if (g_guided.stage == 3) {
            g_guided.stage = 4;
            RunAsync(window, OnlineAndOpenCommand(g_guided.disk),
                     L"Guided step 4/4: bring the normal NTFS disk online");
        } else {
            ResetGuided();
            ClearVaultUi(true);
            SetText(g_output,
                L"HIDDEN-VAULT SESSION CLOSED\r\n"
                L"File names, paths and preview text were cleared from this window.\r\n"
                L"The on-disk HPA was verified and re-enabled. The local .nth working copy still exists until you remove it yourself.\r\n");
            SetText(g_status, L"Normal disk mode — concealed vault protected, Windows volume online");
            SetText(g_modeLabel, L"CURRENT MODE: NORMAL DISK ONLINE / HPA CONCEALED");
            SetText(g_nextAction,
                L"Use the NTFS drive normally in File Explorer. To access concealed files, return here and choose Open Hidden Vault.");
            SetText(g_locationLabel,
                L"FILES ARE HIDDEN IN THE HPA — on-screen file names were cleared; any local .nth working copy still exists separately.");
            MessageBoxW(window,
                L"The vault was written and verified, the HPA was enabled, and the normal Windows volume was brought online.\n\n"
                L"The visible drive may show a small amount used by NTFS metadata. That is normal.",
                L"Returned to normal disk mode", MB_OK | MB_ICONINFORMATION);
        }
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

void UpdateModeStatus(const std::wstring& output) {
    if (!g_modeLabel || !g_nextAction) return;
    if (output.find(L"HPA state: enabled") != std::wstring::npos) {
        SetText(g_modeLabel, L"CURRENT MODE: HPA CONCEALED");
        SetText(g_nextAction,
            L"The hidden range is protected. Open the normal disk in Explorer, or choose Open Hidden Vault to access concealed files.");
        SetText(g_locationLabel,
            L"FILES ARE HIDDEN IN THE HPA — final physical sectors are outside Windows' reported capacity and have no drive letter.");
    } else if (output.find(L"HPA state: disabled") != std::wstring::npos ||
               output.find(L"visible sectors. The temporary HPA is active") == std::wstring::npos &&
               output.find(L"native capacity") != std::wstring::npos) {
        SetText(g_modeLabel, L"CURRENT MODE: NATIVE CAPACITY EXPOSED");
        SetText(g_nextAction,
            L"Keep the physical disk offline. Read or edit the working vault, then use Save changes & return to normal disk.");
        SetText(g_locationLabel,
            L"HPA IS NOT ACTIVE — keep the disk offline. Raw tools can access the final sectors until you conceal them again.");
    }
}

void PopulateVaultList(const std::wstring& output) {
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
        ++row;
    }
}

void HandleCommand(HWND window, int id) {
    std::wstring disk, serial, size, image, vaultPath, newPath, local;
    if (!g_busy && StartsNewConsoleRound(id) && g_output) SetText(g_output, L"");
    switch (id) {
        case ID_LIST_DISKS:
            RunHardware(window, {L"--list"}, L"List physical disks");
            break;
        case ID_ATA_TEST:
            if (RequireDiskNumber(window, disk))
                RunHardware(window, {L"--disk", disk}, L"ATA test on PhysicalDrive" + disk);
            break;
        case ID_PLAN:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_size, L"the HPA size", size))
                RunHardware(window, {L"--plan-hpa", L"--disk", disk, L"--size-mib", size},
                            L"Read-only HPA plan for PhysicalDrive" + disk);
            break;
        case ID_OFFLINE:
            if (RequireDiskNumber(window, disk)) {
                RunAsync(window, OfflineCommand(disk),
                         L"Set PhysicalDrive" + disk + L" offline");
            }
            break;
        case ID_WRITE_IMAGE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_image, L"the vault image", image) &&
                Confirm(window, L"Overwrite final disk range",
                        L"This writes the entire vault image into the final sectors of the selected disposable disk. Continue?")) {
                const std::wstring phrase = L"WRITE HPA IMAGE PHYSICALDRIVE" + disk;
                RunHardware(window, {L"--write-hpa-image", L"--disk", disk,
                            L"--image", image, L"--serial", serial},
                            L"Write and verify vault image on PhysicalDrive" + disk,
                            NarrowAscii(phrase) + "\r\n");
            }
            break;
        case ID_CREATE_HPA:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) &&
                Confirm(window, L"Create temporary HPA",
                        L"This changes the drive's reported capacity. Continue only after the planner and image write pass.")) {
                const std::wstring phrase = L"CREATE HPA PHYSICALDRIVE" + disk;
                RunHardware(window, {L"--create-hpa", L"--disk", disk,
                            L"--size-mib", size, L"--serial", serial},
                            L"Create temporary HPA on PhysicalDrive" + disk,
                            NarrowAscii(phrase) + "\r\n");
            }
            break;
        case ID_RESTORE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Confirm(window, L"Expose native capacity",
                        L"Restore the drive's full native capacity and expose the HPA range?")) {
                const std::wstring phrase = L"RESTORE NATIVE PHYSICALDRIVE" + disk;
                RunHardware(window, {L"--restore-native", L"--disk", disk,
                            L"--serial", serial},
                            L"Restore native capacity on PhysicalDrive" + disk,
                            NarrowAscii(phrase) + "\r\n");
            }
            break;
        case ID_READ_IMAGE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size)) {
                const auto selected = ChooseFile(window, true, L"Save exposed vault image",
                    L"NothingThere vault (*.nth)\0*.nth\0All files\0*.*\0", L"nth");
                if (selected) {
                    SetText(g_image, *selected);
                    RunHardware(window, {L"--read-hpa-image", L"--disk", disk,
                                L"--image", *selected, L"--size-mib", size,
                                L"--serial", serial},
                                L"Read exposed HPA into " + *selected);
                }
            }
            break;
        case ID_DESTROY:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) &&
                Confirm(window, L"Permanently zero hidden range",
                        L"This permanently overwrites and verifies the complete final range with zeros. This cannot be undone. Continue?")) {
                const std::wstring phrase = L"DESTROY HPA PHYSICALDRIVE" + disk;
                RunHardware(window, {L"--destroy-hpa", L"--disk", disk,
                            L"--size-mib", size, L"--serial", serial},
                            L"Destroy HPA data on PhysicalDrive" + disk,
                            NarrowAscii(phrase) + "\r\n");
            }
            break;
        case ID_BROWSE_IMAGE: {
            const auto selected = ChooseFile(window, false, L"Select NothingThere vault",
                L"NothingThere vault (*.nth)\0*.nth\0All files\0*.*\0");
            if (selected) SetText(g_image, *selected);
            break;
        }
        case ID_BROWSE_LOCAL: {
            const auto selected = ChooseFile(window, false, L"Select local file",
                L"Text files (*.txt)\0*.txt\0All files\0*.*\0");
            if (selected) SetText(g_localFile, *selected);
            break;
        }
        case ID_NEW_VAULT:
            if (!Require(window, g_size, L"the vault size", size)) break;
            image = GetText(g_image);
            if (image.empty()) {
                const auto selected = ChooseFile(window, true, L"Create NothingThere vault",
                    L"NothingThere vault (*.nth)\0*.nth\0All files\0*.*\0", L"nth");
                if (!selected) break;
                image = *selected;
                SetText(g_image, image);
            }
            RunStore(window, {L"create", image, size}, L"Create vault " + image);
            break;
        case ID_LIST_VAULT:
            if (Require(window, g_image, L"the vault image", image))
                RunStore(window, {L"list", image}, L"List vault contents", true);
            break;
        case ID_VERIFY_VAULT:
            if (Require(window, g_image, L"the vault image", image))
                RunStore(window, {L"verify", image}, L"Verify vault integrity");
            break;
        case ID_PREVIEW_TEXT:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the selected vault file", vaultPath))
                RunStore(window, {L"show", image, vaultPath},
                         L"View concealed text file " + vaultPath);
            break;
        case ID_MKDIR:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the vault path", vaultPath))
                RunStore(window, {L"mkdir", image, vaultPath}, L"Create directory " + vaultPath);
            break;
        case ID_IMPORT:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_localFile, L"the local file", local) &&
                Require(window, g_vaultPath, L"the destination vault path", vaultPath))
                RunStore(window, {L"put", image, local, vaultPath}, L"Import file to " + vaultPath);
            break;
        case ID_EXPORT:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the source vault path", vaultPath)) {
                const auto selected = ChooseFile(window, true, L"Export concealed file",
                    L"Text files (*.txt)\0*.txt\0All files\0*.*\0", L"txt");
                if (selected) RunStore(window, {L"get", image, vaultPath, *selected},
                                       L"Export " + vaultPath + L" to " + *selected);
            }
            break;
        case ID_RENAME:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the current vault path", vaultPath) &&
                Require(window, g_newPath, L"the new vault path", newPath))
                RunStore(window, {L"rename", image, vaultPath, newPath},
                         L"Rename " + vaultPath + L" to " + newPath);
            break;
        case ID_DELETE:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the vault path", vaultPath) &&
                Confirm(window, L"Delete vault entry", L"Delete " + vaultPath + L" from the live vault namespace?"))
                RunStore(window, {L"delete", image, vaultPath}, L"Delete " + vaultPath);
            break;
        case ID_HELP:
            MessageBoxW(window,
                L"WHERE THE FILES ARE\n"
                L"While editing, files are inside the local .nth working copy shown at the top. After Check, write & hide, that complete image also occupies the final physical sectors of the SATA disk. ATA SET MAX removes those sectors from the capacity reported to Windows. The HPA has no drive letter.\n\n"
                L"HOW TO SEE HIDDEN FILES\n"
                L"Open the Hidden files tab and choose Open hidden vault. NothingThere takes the normal disk offline, exposes native capacity, recovers a new .nth working copy, verifies CRC, and lists its files. Select a file and choose View selected .txt to display verified content in the live console. Export copy creates a normal Windows file.\n\n"
                L"HOW TO HIDE THEM AGAIN\n"
                L"Choose Save changes & hide again. NothingThere writes and reads back every byte, enables the HPA, brings NTFS online, and opens File Explorer.\n\n"
                L"HPA SIZE DOES NOT STACK\n"
                L"A drive has one current visible-capacity boundary. Recreating a 64 MiB HPA replaces the 64 MiB boundary; it does not become 128 MiB. To hide 128 MiB, deliberately create and write one 128 MiB vault.\n\n"
                L"WHAT WINDOWS SEES\n"
                L"Only the separate visible NTFS partition and reduced disk capacity. Concealed names and contents do not appear in Explorer. The HPA is temporary and normally clears after drive power loss, so always run Test ATA after reconnecting.",
                L"NothingThere guided workflow", MB_OK | MB_ICONINFORMATION);
            break;
        case ID_SETUP_HELP:
            MessageBoxW(window,
                L"PREPARE THE NORMAL WINDOWS VOLUME\n\n"
                L"Do this only after Write vault and Conceal HPA both pass, and Test ATA reports HPA state: enabled.\n\n"
                L"1. Bring the disk online.\n"
                L"2. If the visible area is RAW, initialize it as MBR.\n"
                L"3. Create an NTFS partition that ends at least 1 MiB before the HPA boundary.\n"
                L"4. Never use Extend Volume on the remaining space.\n\n"
                L"NothingThere does not silently format or resize disks because choosing the wrong disk would destroy data. See README.md for the guarded PowerShell procedure.",
                L"First-time normal-volume preparation",
                MB_OK | MB_ICONINFORMATION);
            break;
        case ID_PREPARE_HIDE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial (run Test ATA first)", serial) &&
                Require(window, g_size, L"the hidden-area size", size) &&
                Require(window, g_image, L"the populated working vault", image) &&
                Confirm(window, L"Check, write and hide vault",
                    L"NothingThere will run the read-only safety plan, take the selected disk offline, write and verify the complete vault image, then reduce the reported ATA capacity to conceal it.\n\nContinue?")) {
                g_guided = {GuidedFlow::PrepareAndHide, 1, disk, serial, size, image};
                RunStore(window, {L"verify", image},
                         L"Setup step 1/5: verify the working vault");
            }
            break;
        case ID_OPEN_HIDDEN:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the hidden-area size", size)) {
                const auto selected = ChooseFile(window, true,
                    L"Save a new working copy of the hidden vault",
                    L"NothingThere vault (*.nth)\0*.nth\0All files\0*.*\0", L"nth");
                if (!selected) break;
                if (GetFileAttributesW(selected->c_str()) != INVALID_FILE_ATTRIBUTES) {
                    MessageBoxW(window,
                        L"Choose a new filename. HPA recovery deliberately refuses to overwrite an existing evidence file.",
                        L"New filename required", MB_OK | MB_ICONWARNING);
                    break;
                }
                if (!Confirm(window, L"Open hidden vault",
                    L"The normal Windows volume will temporarily disappear while the disk is offline.\n\n"
                    L"NothingThere will expose the HPA, read it into the selected working file, verify it, and display its contents. Continue?"))
                    break;
                SetText(g_image, *selected);
                g_guided = {GuidedFlow::OpenHidden, 1, disk, serial, size, *selected};
                RunAsync(window, OfflineCommand(disk),
                         L"Guided step 1/5: take the disk offline");
            }
            break;
        case ID_SAVE_AND_HIDE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the hidden-area size", size) &&
                Require(window, g_image, L"the working vault image", image) &&
                Confirm(window, L"Save and conceal vault",
                    L"NothingThere will overwrite the configured final disk range with this working vault, verify every byte, enable the HPA, and return the normal NTFS volume to File Explorer.\n\nContinue?")) {
                g_guided = {GuidedFlow::SaveAndHide, 1, disk, serial, size, image};
                RunAsync(window, OfflineCommand(disk),
                         L"Guided step 1/4: take the disk offline");
            }
            break;
        case ID_SHOW_NORMAL:
        case ID_ONLINE:
            if (RequireDiskNumber(window, disk) &&
                Confirm(window, L"Open normal disk",
                    L"Only continue if Test ATA reports HPA state: enabled.\n\n"
                    L"This brings the Windows partition online and opens it in File Explorer. It does not create or conceal an HPA."))
                RunAsync(window, OnlineAndOpenCommand(disk),
                         L"Bring PhysicalDrive" + disk + L" online and open File Explorer");
            break;
        case ID_VERIFY_AND_OPEN:
            if (RequireDiskNumber(window, disk)) {
                g_guided = {GuidedFlow::VerifyAndOpen, 1, disk, {}, {}, {}};
                RunHardware(window, {L"--disk", disk},
                            L"Normal-disk step 1/2: verify that the HPA is enabled");
            }
            break;
        case ID_EXPOSE_EXISTING:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial (run Test ATA first)", serial) &&
                Confirm(window, L"Inspect and expose existing HPA",
                    L"NothingThere will first confirm an active HPA with read-only ATA commands, take the disk offline, restore native capacity without erasing the final sectors, then verify that the HPA is disabled.\n\n"
                    L"The disk will remain offline. Recover the vault or overwrite it before bringing the disk online. Continue?")) {
                g_guided = {GuidedFlow::ExposeExisting, 1, disk, serial, {}, {}};
                RunHardware(window, {L"--disk", disk},
                            L"Expose step 1/4: inspect the current HPA state (read-only)");
            }
            break;
        case ID_CLEAR_LOG:
            SetText(g_output, L"");
            break;
        default:
            break;
    }
}

#if 0 // Retained temporarily as a layout reference for the guided redesign.
void CreateInterface(HWND window) {
    g_font = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    AddControl(window, L"STATIC", L"NothingThere", SS_LEFT, 22, 14, 300, 35);
    HWND subtitle = AddControl(window, L"STATIC",
        L"Experimental HPA lifecycle and concealed file-store manager",
        SS_LEFT, 24, 46, 600, 20);
    SendMessageW(subtitle, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);

    AddControl(window, L"BUTTON", L"Hardware and HPA", BS_GROUPBOX,
               18, 72, 552, 282);
    AddControl(window, L"STATIC", L"Disk number", SS_LEFT, 36, 105, 88, 20);
    g_disk = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        126, 101, 60, 25, ID_DISK, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"ATA serial", SS_LEFT, 205, 105, 75, 20);
    g_serial = AddControl(window, L"EDIT", L"",
                          WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                          282, 101, 267, 25, ID_SERIAL, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Size (MiB)", SS_LEFT, 36, 140, 88, 20);
    g_size = AddControl(window, L"EDIT", L"64", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        126, 136, 60, 25, ID_SIZE, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Vault image", SS_LEFT, 205, 140, 75, 20);
    g_image = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                         282, 136, 206, 25, ID_IMAGE, WS_EX_CLIENTEDGE);
    AddButton(window, L"Browse...", 493, 134, 56, ID_BROWSE_IMAGE);

    AddButton(window, L"1. Detect disks", 36, 177, 155, ID_LIST_DISKS);
    AddButton(window, L"2. Test ATA", 200, 177, 155, ID_ATA_TEST);
    AddButton(window, L"3. Plan HPA", 364, 177, 155, ID_PLAN);
    AddButton(window, L"Set disk offline", 36, 215, 155, ID_OFFLINE);
    AddButton(window, L"Write vault to disk", 200, 215, 155, ID_WRITE_IMAGE, true);
    AddButton(window, L"Conceal / create HPA", 364, 215, 155, ID_CREATE_HPA, true);
    AddButton(window, L"Expose native capacity", 36, 253, 155, ID_RESTORE, true);
    AddButton(window, L"Read disk to vault", 200, 253, 155, ID_READ_IMAGE);
    AddButton(window, L"Zero and destroy", 364, 253, 155, ID_DESTROY, true);
    AddControl(window, L"STATIC",
        L"Capacity-changing actions are temporary and limited to the guarded 28-bit path.",
        SS_LEFT, 36, 307, 500, 20);

    AddControl(window, L"BUTTON", L"Vault file manager", BS_GROUPBOX,
               588, 72, 562, 382);
    AddControl(window, L"STATIC", L"Vault path", SS_LEFT, 606, 105, 82, 20);
    g_vaultPath = AddControl(window, L"EDIT", L"/documents/known.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 692, 101, 437, 25,
        ID_VAULT_PATH, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"New path", SS_LEFT, 606, 140, 82, 20);
    g_newPath = AddControl(window, L"EDIT", L"/documents/renamed.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 692, 136, 437, 25,
        ID_NEW_PATH, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Local file", SS_LEFT, 606, 175, 82, 20);
    g_localFile = AddControl(window, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 692, 171, 374, 25,
        ID_LOCAL_FILE, WS_EX_CLIENTEDGE);
    AddButton(window, L"Browse...", 1072, 169, 57, ID_BROWSE_LOCAL);
    g_vaultList = AddControl(window, WC_LISTVIEWW, L"",
        WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
        606, 205, 523, 100, 0, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(g_vaultList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    column.pszText = const_cast<wchar_t*>(L"Path");
    column.cx = 315;
    ListView_InsertColumn(g_vaultList, 0, &column);
    column.pszText = const_cast<wchar_t*>(L"Type");
    column.cx = 80;
    ListView_InsertColumn(g_vaultList, 1, &column);
    column.pszText = const_cast<wchar_t*>(L"Bytes");
    column.cx = 105;
    ListView_InsertColumn(g_vaultList, 2, &column);

    AddButton(window, L"Create vault", 606, 315, 162, ID_NEW_VAULT);
    AddButton(window, L"Refresh contents", 777, 315, 162, ID_LIST_VAULT);
    AddButton(window, L"Verify CRC", 948, 315, 162, ID_VERIFY_VAULT);
    AddButton(window, L"Create folder", 606, 353, 162, ID_MKDIR);
    AddButton(window, L"Import / replace", 777, 353, 162, ID_IMPORT);
    AddButton(window, L"Export file", 948, 353, 162, ID_EXPORT);
    AddButton(window, L"Rename", 606, 391, 162, ID_RENAME);
    AddButton(window, L"Delete", 777, 391, 162, ID_DELETE, true);
    AddButton(window, L"Clear output", 948, 391, 162, ID_CLEAR_LOG);

    AddControl(window, L"BUTTON", L"Operation output and audit evidence", BS_GROUPBOX,
               18, 465, 1132, 334);
    g_output = AddControl(window, L"EDIT",
        L"Start with Detect disks, Test ATA, and Plan HPA.\r\n"
        L"The GUI calls the same guarded command-line backends documented in README.md.\r\n",
        WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        36, 494, 1094, 283, ID_OUTPUT, WS_EX_CLIENTEDGE);
    g_status = AddControl(window, L"STATIC", L"Ready", SS_LEFT,
                          22, 810, 900, 22, ID_STATUS);
}
#endif

#if 0 // Previous single-page layout retained as a short-term design reference.
void CreateGuidedInterface(HWND window) {
    g_font = CreateFontW(-17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_titleFont = CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_headingFont = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_BALLOON, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, g_instance, nullptr);
    SendMessageW(g_tooltip, TTM_SETMAXTIPWIDTH, 0, 420);

    g_headerBrush = CreateSolidBrush(RGB(28, 55, 82));
    AddControl(window, L"STATIC", L"", SS_OWNERDRAW, 0, 0, 1310, 66, ID_HEADER);
    HWND title = AddControl(window, L"STATIC", L"NothingThere", SS_LEFT,
                            24, 15, 330, 40);
    SetWindowLongPtrW(title, GWLP_USERDATA, 2);
    SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(g_titleFont), TRUE);
    HWND subtitle = AddControl(window, L"STATIC",
        L"Use a SATA disk normally in Windows while a separate HPA vault remains concealed.",
        SS_LEFT, 360, 25, 850, 25);
    SetWindowLongPtrW(subtitle, GWLP_USERDATA, 2);
    AddControl(window, L"STATIC", L"", SS_ETCHEDHORZ, 20, 62, 1250, 2);

    AddControl(window, L"BUTTON", L"Quick guide", BS_GROUPBOX,
               18, 78, 300, 842);
    HWND guideTitle = AddControl(window, L"STATIC", L"Two everyday modes", SS_LEFT,
                                 36, 108, 245, 26);
    SendMessageW(guideTitle, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(window, L"STATIC",
        L"NORMAL DISK MODE\n"
        L"Your NTFS volume appears in File Explorer. Its capacity is smaller by the configured HPA size. A small amount of NTFS metadata will appear as used space.",
        SS_LEFT, 36, 142, 250, 105);
    AddControl(window, L"STATIC",
        L"HIDDEN VAULT MODE\n"
        L"The normal volume is taken offline while NothingThere exposes and reads the vault. Concealed files appear in this app—not in File Explorer.",
        SS_LEFT, 36, 257, 250, 105);
    AddControl(window, L"STATIC", L"First-time setup", SS_LEFT,
               36, 378, 245, 25);
    AddControl(window, L"STATIC",
        L"1  Detect the physical disk\n"
        L"2  Test ATA pass-through\n"
        L"3  Create or select a vault\n"
        L"4  Plan and write the HPA\n"
        L"5  Conceal it, then prepare NTFS\n\n"
        L"Always verify the disk number, ATA serial, and PASS results before a changing operation.",
        SS_LEFT, 36, 410, 250, 190);
    HWND warning = AddControl(window, L"STATIC",
        L"IMPORTANT\nThe HPA is temporary. Power cycling normally exposes native capacity. Never extend the visible partition into unallocated space.",
        SS_LEFT, 36, 622, 250, 100);
    SendMessageW(warning, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    HWND help = AddButton(window, L"Help and workflow explanation", 36, 850, 250, ID_HELP);
    AddTip(help, L"Explains normal mode, hidden-vault mode, and the safe return workflow.");

    AddControl(window, L"BUTTON", L"1. Device and vault configuration", BS_GROUPBOX,
               335, 78, 940, 132);
    AddControl(window, L"STATIC", L"Physical disk", SS_LEFT, 354, 108, 92, 20);
    g_disk = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        450, 104, 62, 26, ID_DISK, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"ATA serial", SS_LEFT, 530, 108, 76, 20);
    g_serial = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                          610, 104, 282, 26, ID_SERIAL, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Hidden MiB", SS_LEFT, 910, 108, 82, 20);
    g_size = AddControl(window, L"EDIT", L"64", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        996, 104, 70, 26, ID_SIZE, WS_EX_CLIENTEDGE);
    HWND detect = AddButton(window, L"Detect disks", 1085, 102, 168, ID_LIST_DISKS);
    AddControl(window, L"STATIC", L"Working vault", SS_LEFT, 354, 153, 92, 20);
    g_image = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                         450, 149, 636, 26, ID_IMAGE, WS_EX_CLIENTEDGE);
    HWND browseVault = AddButton(window, L"Browse vault…", 1098, 146, 155, ID_BROWSE_IMAGE);
    AddTip(detect, L"Lists Windows physical disks. Match the USB model, capacity, and serial carefully.");
    AddTip(browseVault, L"Select a local .nth working vault. This file is written to or recovered from the HPA.");

    AddControl(window, L"BUTTON", L"2. Everyday mode controls", BS_GROUPBOX,
               335, 220, 940, 145);
    AddControl(window, L"STATIC",
        L"Use these guided actions after first-time setup. Each action stops immediately if a guarded backend check fails.",
        SS_LEFT, 354, 247, 880, 22);
    HWND openHidden = AddButton(window, L"Open hidden vault", 354, 282, 270, ID_OPEN_HIDDEN);
    HWND saveHide = AddButton(window, L"Save changes && return to normal disk", 638, 282, 330, ID_SAVE_AND_HIDE, true);
    HWND showNormal = AddButton(window, L"Open normal disk in Explorer", 982, 282, 270, ID_SHOW_NORMAL);
    AddControl(window, L"STATIC",
        L"Offline → expose → recover → verify",
        SS_CENTER, 354, 320, 270, 20);
    AddControl(window, L"STATIC",
        L"Verify write → conceal → online",
        SS_CENTER, 638, 320, 330, 20);
    AddControl(window, L"STATIC",
        L"Use only when HPA is enabled",
        SS_CENTER, 982, 320, 270, 20);
    AddTip(openHidden, L"Automates taking the disk offline, exposing native capacity, recovering the HPA to a new .nth file, verifying CRC, and listing files.");
    AddTip(saveHide, L"Writes the current working vault back, verifies it byte-for-byte, enables the HPA, brings NTFS online, and opens File Explorer.");
    AddTip(showNormal, L"Brings an already-prepared NTFS partition online and opens it. This does not conceal the HPA by itself.");

    AddControl(window, L"BUTTON", L"3. Files inside the hidden vault", BS_GROUPBOX,
               335, 375, 940, 300);
    AddControl(window, L"STATIC", L"Vault path", SS_LEFT, 354, 405, 82, 20);
    g_vaultPath = AddControl(window, L"EDIT", L"/documents/known.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 440, 401, 420, 26,
        ID_VAULT_PATH, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"New path", SS_LEFT, 875, 405, 72, 20);
    g_newPath = AddControl(window, L"EDIT", L"/documents/renamed.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 950, 401, 303, 26,
        ID_NEW_PATH, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Local file", SS_LEFT, 354, 443, 82, 20);
    g_localFile = AddControl(window, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 440, 439, 646, 26,
        ID_LOCAL_FILE, WS_EX_CLIENTEDGE);
    HWND browseLocal = AddButton(window, L"Browse file…", 1098, 436, 155, ID_BROWSE_LOCAL);
    g_vaultList = AddControl(window, WC_LISTVIEWW, L"",
        WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
        354, 478, 633, 135, 0, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(g_vaultList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    column.pszText = const_cast<wchar_t*>(L"Path");
    column.cx = 390;
    ListView_InsertColumn(g_vaultList, 0, &column);
    column.pszText = const_cast<wchar_t*>(L"Type");
    column.cx = 85;
    ListView_InsertColumn(g_vaultList, 1, &column);
    column.pszText = const_cast<wchar_t*>(L"Bytes");
    column.cx = 130;
    ListView_InsertColumn(g_vaultList, 2, &column);
    HWND createVault = AddButton(window, L"Create new vault", 1002, 478, 251, ID_NEW_VAULT);
    HWND refresh = AddButton(window, L"Refresh file list", 1002, 516, 251, ID_LIST_VAULT);
    HWND verify = AddButton(window, L"Verify vault CRC", 1002, 554, 251, ID_VERIFY_VAULT);
    HWND folder = AddButton(window, L"Create folder", 354, 625, 141, ID_MKDIR);
    HWND importFile = AddButton(window, L"Import / replace", 505, 625, 151, ID_IMPORT);
    HWND exportFile = AddButton(window, L"Export selected", 666, 625, 151, ID_EXPORT);
    HWND rename = AddButton(window, L"Rename", 827, 625, 130, ID_RENAME);
    HWND deleteEntry = AddButton(window, L"Delete", 967, 625, 130, ID_DELETE, true);
    AddButton(window, L"Clear output", 1107, 625, 146, ID_CLEAR_LOG);
    AddTip(browseLocal, L"Choose a normal Windows file to import into the working vault.");
    AddTip(createVault, L"Create a blank .nth vault with the configured hidden-area size.");
    AddTip(refresh, L"Read the working vault directory and display its current live entries.");
    AddTip(verify, L"Check superblocks, journal bounds, and CRC-32 for every live file.");
    AddTip(folder, L"Create the directory entered in Vault path.");
    AddTip(importFile, L"Import Local file into Vault path, replacing the live entry if it exists.");
    AddTip(exportFile, L"Export Vault path to a normal local file for independent verification.");
    AddTip(rename, L"Rename Vault path to New path.");
    AddTip(deleteEntry, L"Remove Vault path from the live namespace. Old append-only sectors are not reclaimed in this prototype.");

    AddControl(window, L"BUTTON", L"Advanced setup and evidence tools", BS_GROUPBOX,
               335, 685, 940, 105);
    HWND test = AddButton(window, L"Test ATA", 354, 716, 130, ID_ATA_TEST);
    HWND plan = AddButton(window, L"Plan HPA", 493, 716, 130, ID_PLAN);
    HWND offline = AddButton(window, L"Take offline", 632, 716, 130, ID_OFFLINE);
    HWND online = AddButton(window, L"Bring online", 771, 716, 130, ID_ONLINE);
    HWND write = AddButton(window, L"Write vault", 910, 716, 130, ID_WRITE_IMAGE, true);
    HWND conceal = AddButton(window, L"Conceal HPA", 1049, 716, 130, ID_CREATE_HPA, true);
    HWND expose = AddButton(window, L"Expose", 354, 754, 130, ID_RESTORE, true);
    HWND read = AddButton(window, L"Read HPA", 493, 754, 130, ID_READ_IMAGE);
    HWND destroy = AddButton(window, L"Zero / destroy", 632, 754, 150, ID_DESTROY, true);
    AddTip(test, L"Sends ATA IDENTIFY, READ NATIVE MAX, and DCO IDENTIFY. It also fills the ATA serial field automatically.");
    AddTip(plan, L"Read-only layout check. Requires enough unpartitioned space plus a 1 MiB safety gap.");
    AddTip(offline, L"Raw disk and capacity-changing operations require the selected disk to be offline.");
    AddTip(online, L"Bring the prepared Windows volume online. Confirm the HPA is enabled first.");
    AddTip(write, L"Write the entire .nth image to the configured final disk range and verify every byte.");
    AddTip(conceal, L"Issue temporary ATA SET MAX so the final range is hidden from normal Windows capacity.");
    AddTip(expose, L"Restore native ATA capacity so NothingThere can read or update the hidden range.");
    AddTip(read, L"Read the exposed final range into a new local .nth working file.");
    AddTip(destroy, L"Permanently overwrite the configured final range with zeroes and verify it. This cannot be undone.");

    AddControl(window, L"BUTTON", L"Operation output and audit evidence", BS_GROUPBOX,
               335, 800, 940, 125);
    g_output = AddControl(window, L"EDIT",
        L"READY — Start with Detect disks, Test ATA, and Plan HPA.\r\n"
        L"Hover over any button for help. Full results are also saved to nothingthere-gui.log.\r\n",
        WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        354, 828, 899, 78, ID_OUTPUT, WS_EX_CLIENTEDGE);
    g_status = AddControl(window, L"STATIC",
        L"Ready — verify the physical disk before continuing", SS_LEFT,
        22, 936, 1220, 24, ID_STATUS);
}
#endif

#if 0 // Superseded by the task-focused interface below.
void CreateTabbedInterface(HWND window) {
    g_font = CreateFontW(-17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_titleFont = CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_headingFont = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_BALLOON, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, g_instance, nullptr);
    SendMessageW(g_tooltip, TTM_SETMAXTIPWIDTH, 0, 440);

    g_headerBrush = CreateSolidBrush(RGB(28, 55, 82));
    AddControl(window, L"STATIC", L"", SS_OWNERDRAW, 0, 0, 1220, 68, ID_HEADER);
    HWND title = AddControl(window, L"STATIC", L"NothingThere", SS_LEFT,
                            24, 14, 310, 42);
    SetWindowLongPtrW(title, GWLP_USERDATA, 2);
    SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(g_titleFont), TRUE);
    HWND subtitle = AddControl(window, L"STATIC",
        L"Normal Windows disk + concealed HPA vault",
        SS_LEFT, 350, 25, 650, 25);
    SetWindowLongPtrW(subtitle, GWLP_USERDATA, 2);
    HWND help = AddButton(window, L"Help", 1082, 18, 105, ID_HELP);
    AddTip(help, L"Explain both modes, the guided transitions, and the HPA safety rules.");

    AddControl(window, L"BUTTON", L"Selected device and working vault", BS_GROUPBOX,
               18, 78, 1180, 105);
    AddControl(window, L"STATIC", L"Disk", SS_LEFT, 36, 108, 42, 20);
    g_disk = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        80, 104, 62, 27, ID_DISK, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"ATA serial", SS_LEFT, 160, 108, 78, 20);
    g_serial = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                          240, 104, 280, 27, ID_SERIAL, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Hidden MiB", SS_LEFT, 538, 108, 95, 20);
    g_size = AddControl(window, L"EDIT", L"64", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        640, 104, 70, 27, ID_SIZE, WS_EX_CLIENTEDGE);
    HWND detect = AddButton(window, L"Detect disks", 725, 101, 140, ID_LIST_DISKS);
    HWND test = AddButton(window, L"Test ATA", 875, 101, 130, ID_ATA_TEST);
    AddControl(window, L"STATIC", L"Working vault", SS_LEFT, 36, 151, 112, 20);
    g_image = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                         155, 147, 839, 27, ID_IMAGE, WS_EX_CLIENTEDGE);
    HWND browseVault = AddButton(window, L"Browse…", 1006, 144, 170, ID_BROWSE_IMAGE);
    AddTip(detect, L"List physical disks. Confirm the USB model and capacity before choosing a disk number.");
    AddTip(test, L"Run read-only ATA checks and automatically fill the drive-reported ATA serial.");
    AddTip(browseVault, L"Choose a local .nth working vault to edit or write into the HPA.");

    g_tabs = AddControl(window, WC_TABCONTROLW, L"",
        WS_TABSTOP | TCS_TABS | TCS_FIXEDWIDTH,
        18, 194, 1180, 610, ID_TABS, WS_EX_CONTROLPARENT);
    SendMessageW(g_tabs, TCM_SETITEMSIZE, 0, MAKELPARAM(205, 34));
    const std::array<const wchar_t*, 5> tabNames{
        L"Home", L"First-time setup", L"Hidden vault", L"Normal disk", L"Advanced && evidence"};
    for (int index = 0; index < static_cast<int>(tabNames.size()); ++index) {
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t*>(tabNames[static_cast<std::size_t>(index)]);
        TabCtrl_InsertItem(g_tabs, index, &item);
    }

    RECT pageRect{10, 42, 1168, 598};
    for (int index = 0; index < 5; ++index) {
        HWND page = AddControl(g_tabs, L"STATIC", L"", SS_LEFT,
            pageRect.left, pageRect.top, pageRect.right - pageRect.left,
            pageRect.bottom - pageRect.top, 0, WS_EX_CONTROLPARENT);
        SetWindowSubclass(page, PageSubclassProcedure,
                          static_cast<UINT_PTR>(index + 1), 0);
        g_pages.push_back(page);
    }

    // Home
    HWND home = g_pages[0];
    HWND homeHeading = AddControl(home, L"STATIC", L"What would you like to do?", SS_LEFT,
                                  28, 22, 520, 30);
    SendMessageW(homeHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(home, L"STATIC",
        L"Use the large guided actions below for normal daily use. The app stops the sequence if any verification fails.",
        SS_LEFT, 28, 58, 1020, 24);
    AddControl(home, L"BUTTON", L"Use concealed files", BS_GROUPBOX,
               28, 95, 520, 215);
    AddControl(home, L"STATIC",
        L"Temporarily take the Windows disk offline, expose the HPA, recover and verify the vault, then show its files inside NothingThere.",
        SS_LEFT, 50, 130, 475, 76);
    HWND openHidden = AddTallButton(home, L"OPEN HIDDEN VAULT", 50, 210, 475, ID_OPEN_HIDDEN);
    AddControl(home, L"STATIC", L"Offline → expose → recover → verify → display",
               SS_CENTER, 50, 266, 475, 22);
    AddControl(home, L"BUTTON", L"Use the disk normally", BS_GROUPBOX,
               575, 95, 520, 215);
    AddControl(home, L"STATIC",
        L"After the vault is concealed, bring the NTFS partition online and open the normal drive in File Explorer.",
        SS_LEFT, 597, 130, 475, 62);
    HWND normalDisk = AddTallButton(home, L"OPEN NORMAL DISK IN EXPLORER", 597, 205, 475, ID_SHOW_NORMAL);
    AddControl(home, L"STATIC", L"Requires Test ATA to report HPA state: enabled",
               SS_CENTER, 597, 260, 475, 22);
    AddControl(home, L"BUTTON", L"Live guidance", BS_GROUPBOX,
               28, 330, 1067, 150);
    g_modeLabel = AddControl(home, L"STATIC", L"CURRENT MODE: RUN TEST ATA TO DETECT",
                             SS_LEFT, 52, 365, 1000, 28);
    SendMessageW(g_modeLabel, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    g_nextAction = AddControl(home, L"STATIC",
        L"Start with Detect disks, enter the correct disk number, then click Test ATA. The ATA serial will be filled automatically.",
        SS_LEFT, 52, 405, 1000, 55);
    AddTip(openHidden, L"Guided five-step recovery: offline, expose, read HPA, verify CRC, list files.");
    AddTip(normalDisk, L"Bring the prepared NTFS partition online and open its drive letter. This does not conceal an exposed HPA.");

    // First-time setup
    HWND setup = g_pages[1];
    HWND setupHeading = AddControl(setup, L"STATIC", L"First-time setup checklist", SS_LEFT,
                                   28, 20, 520, 30);
    SendMessageW(setupHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(setup, L"STATIC",
        L"Complete these in order on a disposable SATA test disk. Require PASS before moving to the next step.",
        SS_LEFT, 28, 55, 1030, 24);
    struct SetupRow { const wchar_t* number; const wchar_t* title; const wchar_t* detail; const wchar_t* button; int id; bool danger; };
    const std::array<SetupRow, 7> rows{{
        {L"1", L"Identify the physical disk", L"Match USB model, capacity, and serial. Never guess the disk number.", L"Detect disks", ID_LIST_DISKS, false},
        {L"2", L"Verify ATA pass-through", L"ATA IDENTIFY and native-capacity queries must pass. The ATA serial is captured automatically.", L"Test ATA", ID_ATA_TEST, false},
        {L"3", L"Create and fill a local vault", L"Create a .nth image, then use the Hidden vault tab to add files and verify CRC.", L"Create vault", ID_NEW_VAULT, false},
        {L"4", L"Plan the hidden range", L"Read-only check of capacity, partition boundaries, MBR layout, and the safety gap.", L"Plan HPA", ID_PLAN, false},
        {L"5", L"Protect raw access", L"Take Windows' filesystem stack offline before writing final disk sectors.", L"Take disk offline", ID_OFFLINE, false},
        {L"6", L"Write and verify the vault", L"Write the complete image, flush it, and compare every byte read back from disk.", L"Write vault", ID_WRITE_IMAGE, true},
        {L"7", L"Conceal and prepare normal use", L"Enable the HPA, verify reduced capacity, then prepare an MBR/NTFS visible partition.", L"Conceal HPA", ID_CREATE_HPA, true},
    }};
    int rowY = 88;
    for (const auto& row : rows) {
        HWND number = AddControl(setup, L"STATIC", row.number, SS_CENTER,
                                 34, rowY + 5, 38, 30);
        SendMessageW(number, WM_SETFONT,
                     reinterpret_cast<WPARAM>(g_headingFont), TRUE);
        HWND rowTitle = AddControl(setup, L"STATIC", row.title, SS_LEFT,
                                   85, rowY, 300, 24);
        SendMessageW(rowTitle, WM_SETFONT,
                     reinterpret_cast<WPARAM>(g_headingFont), TRUE);
        AddControl(setup, L"STATIC", row.detail, SS_LEFT,
                   390, rowY + 2, 510, 42);
        AddButton(setup, row.button, 925, rowY + 2, 190, row.id, row.danger);
        rowY += 62;
    }
    HWND prepHelp = AddButton(setup, L"How to prepare the normal NTFS area", 820, 518, 295, ID_SETUP_HELP);
    AddTip(prepHelp, L"Explain why formatting is not automated and how the visible NTFS partition must stop before the HPA boundary.");

    // Hidden vault
    HWND vault = g_pages[2];
    HWND vaultHeading = AddControl(vault, L"STATIC", L"Hidden vault workspace", SS_LEFT,
                                   28, 18, 420, 30);
    SendMessageW(vaultHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(vault, L"STATIC",
        L"Open the HPA into a verified working copy, edit files here, then save and reconceal before returning to Explorer.",
        SS_LEFT, 28, 52, 1070, 24);
    HWND openVault = AddTallButton(vault, L"OPEN HIDDEN VAULT", 28, 84, 300, ID_OPEN_HIDDEN);
    HWND saveVault = AddTallButton(vault, L"SAVE CHANGES && RETURN TO NORMAL DISK",
                                   342, 84, 420, ID_SAVE_AND_HIDE, true);
    HWND verifyVault = AddTallButton(vault, L"VERIFY WORKING VAULT", 776, 84, 320, ID_VERIFY_VAULT);
    AddControl(vault, L"STATIC", L"Vault path", SS_LEFT, 28, 157, 86, 20);
    g_vaultPath = AddControl(vault, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 116, 153, 435, 27,
        ID_VAULT_PATH, WS_EX_CLIENTEDGE);
    AddControl(vault, L"STATIC", L"New path", SS_LEFT, 570, 157, 75, 20);
    g_newPath = AddControl(vault, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 647, 153, 449, 27,
        ID_NEW_PATH, WS_EX_CLIENTEDGE);
    AddControl(vault, L"STATIC", L"Local file", SS_LEFT, 28, 195, 86, 20);
    g_localFile = AddControl(vault, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 116, 191, 800, 27,
        ID_LOCAL_FILE, WS_EX_CLIENTEDGE);
    HWND browseLocal = AddButton(vault, L"Browse file…", 930, 188, 166, ID_BROWSE_LOCAL);
    g_vaultList = AddControl(vault, WC_LISTVIEWW, L"",
        WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
        28, 232, 780, 225, 0, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(g_vaultList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    column.pszText = const_cast<wchar_t*>(L"Path");
    column.cx = 500;
    ListView_InsertColumn(g_vaultList, 0, &column);
    column.pszText = const_cast<wchar_t*>(L"Type");
    column.cx = 95;
    ListView_InsertColumn(g_vaultList, 1, &column);
    column.pszText = const_cast<wchar_t*>(L"Bytes");
    column.cx = 150;
    ListView_InsertColumn(g_vaultList, 2, &column);
    HWND createVault = AddButton(vault, L"Create new vault", 830, 232, 266, ID_NEW_VAULT);
    HWND refresh = AddButton(vault, L"Refresh file list", 830, 272, 266, ID_LIST_VAULT);
    HWND folder = AddButton(vault, L"Create folder", 830, 312, 266, ID_MKDIR);
    HWND importFile = AddButton(vault, L"Import / replace file", 830, 352, 266, ID_IMPORT);
    HWND exportFile = AddButton(vault, L"Export selected file", 830, 392, 266, ID_EXPORT);
    HWND rename = AddButton(vault, L"Rename selected entry", 28, 474, 250, ID_RENAME);
    HWND deleteEntry = AddButton(vault, L"Delete selected entry", 292, 474, 250, ID_DELETE, true);
    AddTip(openVault, L"Take the disk offline, expose native capacity, recover the HPA, verify it, and show its files.");
    AddTip(saveVault, L"Write and verify the working vault, enable the HPA, bring NTFS online, and open File Explorer.");
    AddTip(verifyVault, L"Check duplicate superblocks, journal bounds, and CRC-32 for every live file.");
    AddTip(browseLocal, L"Choose a normal Windows file to import into the working vault.");
    AddTip(createVault, L"Create a blank .nth vault using Hidden MiB as its total image size.");
    AddTip(refresh, L"List the current live files and directories in the selected working vault.");
    AddTip(folder, L"Create the directory entered in Vault path.");
    AddTip(importFile, L"Copy Local file into Vault path, replacing the live entry if it exists.");
    AddTip(exportFile, L"Export Vault path to a normal Windows file for independent hash verification.");
    AddTip(rename, L"Rename Vault path to New path.");
    AddTip(deleteEntry, L"Remove an entry from the live namespace. Append-only sectors are not reclaimed in this prototype.");

    // Normal disk
    HWND normal = g_pages[3];
    HWND normalHeading = AddControl(normal, L"STATIC", L"Normal Windows disk mode", SS_LEFT,
                                    28, 22, 500, 30);
    SendMessageW(normalHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(normal, L"STATIC",
        L"In this mode, File Explorer sees only the NTFS partition. The configured final disk range remains outside the reported ATA capacity.",
        SS_LEFT, 28, 60, 1060, 45);
    AddControl(normal, L"BUTTON", L"Open the prepared visible disk", BS_GROUPBOX,
               28, 125, 520, 190);
    AddControl(normal, L"STATIC",
        L"First run Test ATA. Continue only when it reports HPA state: enabled. The button brings the disk online and opens its assigned drive letter.",
        SS_LEFT, 52, 165, 470, 68);
    HWND showDisk = AddTallButton(normal, L"OPEN NORMAL DISK IN FILE EXPLORER",
                                  52, 245, 470, ID_SHOW_NORMAL);
    AddControl(normal, L"BUTTON", L"What Windows should show", BS_GROUPBOX,
               575, 125, 520, 190);
    AddControl(normal, L"STATIC",
        L"• Capacity reduced by the reserved HPA size\n"
        L"• Only ordinary visible NTFS files\n"
        L"• A small amount used by NTFS metadata\n"
        L"• Hidden vault files do not appear in Explorer",
        SS_LEFT, 602, 165, 465, 115);
    AddControl(normal, L"BUTTON", L"Safety rules", BS_GROUPBOX,
               28, 338, 1067, 145);
    AddControl(normal, L"STATIC",
        L"Do not initialize, reformat, or extend into unallocated space. The current SET MAX HPA is temporary and normally clears after USB/drive power loss. After reconnecting, run Test ATA and reconceal before normal use.",
        SS_LEFT, 52, 375, 1018, 62);
    HWND normalTest = AddButton(normal, L"Test ATA state", 52, 438, 220, ID_ATA_TEST);
    HWND takeOffline = AddButton(normal, L"Take disk offline", 285, 438, 220, ID_OFFLINE);
    AddTip(showDisk, L"Bring the prepared NTFS volume online and open its drive letter in Explorer.");
    AddTip(normalTest, L"Confirm current/native sectors and whether the HPA is enabled before mounting normally.");
    AddTip(takeOffline, L"Safely remove the disk from normal Windows filesystem access before opening the hidden vault.");

    // Advanced and evidence
    HWND advanced = g_pages[4];
    HWND advancedHeading = AddControl(advanced, L"STATIC", L"Advanced commands and audit evidence", SS_LEFT,
                                      28, 18, 600, 30);
    SendMessageW(advancedHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(advanced, L"STATIC",
        L"Use individual commands for demonstrations, troubleshooting, or report evidence. Guided actions are safer for normal use.",
        SS_LEFT, 28, 52, 1060, 24);
    HWND plan = AddButton(advanced, L"Plan HPA", 28, 86, 125, ID_PLAN);
    HWND offline = AddButton(advanced, L"Take offline", 163, 86, 135, ID_OFFLINE);
    HWND online = AddButton(advanced, L"Bring online", 308, 86, 135, ID_ONLINE);
    HWND write = AddButton(advanced, L"Write vault", 453, 86, 135, ID_WRITE_IMAGE, true);
    HWND conceal = AddButton(advanced, L"Conceal HPA", 598, 86, 145, ID_CREATE_HPA, true);
    HWND expose = AddButton(advanced, L"Expose native", 753, 86, 145, ID_RESTORE, true);
    HWND read = AddButton(advanced, L"Read HPA", 908, 86, 120, ID_READ_IMAGE);
    HWND destroy = AddButton(advanced, L"Zero / destroy", 1038, 86, 120, ID_DESTROY, true);
    AddControl(advanced, L"STATIC",
        L"Complete backend output (also appended to nothingthere-gui.log)",
        SS_LEFT, 28, 135, 700, 22);
    HWND clearOutput = AddButton(advanced, L"Clear output", 1008, 128, 150, ID_CLEAR_LOG);
    g_output = AddControl(advanced, L"EDIT",
        L"READY — Start on Home. Detect the disk and run Test ATA before changing anything.\r\n"
        L"Every backend result and exit code will appear here.\r\n",
        WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        28, 165, 1130, 355, ID_OUTPUT, WS_EX_CLIENTEDGE);
    AddTip(plan, L"Read-only validation of disk type, capacity, MBR layout, partition boundary, and safety gap.");
    AddTip(offline, L"Required before raw transfer or ATA capacity changes.");
    AddTip(online, L"Bring the prepared Windows partition online; verify HPA state first.");
    AddTip(write, L"Write, flush, and byte-for-byte verify the selected vault image in the final disk range.");
    AddTip(conceal, L"Issue temporary ATA SET MAX and verify the reduced sector count through ATA IDENTIFY.");
    AddTip(expose, L"Restore native ATA capacity so the final range can be read or updated.");
    AddTip(read, L"Copy the exposed final range into a new .nth working image.");
    AddTip(destroy, L"Permanently overwrite and verify the configured final range with zeroes.");
    AddTip(clearOutput, L"Clear only the on-screen output. The audit log file is preserved.");

    ShowTabPage(0);
    g_status = AddControl(window, L"STATIC",
        L"Ready — identify the disk and run Test ATA", SS_LEFT,
        22, 818, 1160, 25, ID_STATUS);
}
#endif

void CreateTaskInterface(HWND window) {
    g_font = CreateFontW(-17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_titleFont = CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_headingFont = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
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
    HWND subtitle = AddControl(window, L"STATIC",
        L"Hide files in a SATA drive's Host Protected Area",
        SS_LEFT, 350, 25, 650, 25);
    SetWindowLongPtrW(subtitle, GWLP_USERDATA, 2);
    HWND help = AddButton(window, L"How it works", 1050, 18, 140, ID_HELP);

    AddControl(window, L"BUTTON", L"Disposable test disk and vault settings", BS_GROUPBOX,
               18, 78, 1180, 110);
    AddControl(window, L"STATIC", L"Disk number", SS_LEFT, 36, 108, 92, 20);
    g_disk = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        130, 104, 58, 27, ID_DISK, WS_EX_CLIENTEDGE);
    HWND detect = AddButton(window, L"1  Detect disks", 202, 101, 150, ID_LIST_DISKS);
    HWND test = AddButton(window, L"2  Test ATA", 364, 101, 135, ID_ATA_TEST);
    AddControl(window, L"STATIC", L"ATA serial (automatic)", SS_LEFT, 518, 108, 170, 20);
    g_serial = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP |
                          ES_READONLY, 690, 104, 305, 27, ID_SERIAL, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Hidden size", SS_LEFT, 1010, 108, 93, 20);
    g_size = AddControl(window, L"EDIT", L"64", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        1105, 104, 55, 27, ID_SIZE, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"MiB", SS_LEFT, 1163, 108, 30, 20);

    AddControl(window, L"STATIC", L"Local working copy (.nth; visible in Windows)",
               SS_LEFT, 36, 151, 430, 20);
    g_image = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                         470, 147, 525, 27, ID_IMAGE, WS_EX_CLIENTEDGE);
    HWND browseVault = AddButton(window, L"Browse…", 1008, 144, 168, ID_BROWSE_IMAGE);
    AddTip(detect, L"Lists physical disks. Match the reader name and capacity; never guess the disk number.");
    AddTip(test, L"Sends read-only ATA IDENTIFY and native-capacity queries. A PASS fills the ATA serial field.");
    AddTip(browseVault, L"Select the local .nth working copy used to edit or write the hidden vault.");
    AddTip(help, L"Explains where concealed bytes live, how to open them, and what File Explorer can see.");

    g_tabs = AddControl(window, WC_TABCONTROLW, L"",
        WS_TABSTOP | TCS_TABS | TCS_FIXEDWIDTH,
        18, 198, 1180, 420, ID_TABS, WS_EX_CONTROLPARENT);
    SendMessageW(g_tabs, TCM_SETITEMSIZE, 0, MAKELPARAM(255, 34));
    const std::array<const wchar_t*, 4> tabNames{
        L"1. Setup && hide", L"2. Hidden files", L"3. Normal disk", L"Evidence && recovery"};
    for (int index = 0; index < static_cast<int>(tabNames.size()); ++index) {
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t*>(tabNames[static_cast<std::size_t>(index)]);
        TabCtrl_InsertItem(g_tabs, index, &item);
    }

    RECT pageRect{10, 42, 1168, 407};
    for (int index = 0; index < 4; ++index) {
        HWND page = AddControl(g_tabs, L"STATIC", L"", SS_LEFT,
            pageRect.left, pageRect.top, pageRect.right - pageRect.left,
            pageRect.bottom - pageRect.top, 0, WS_EX_CONTROLPARENT);
        SetWindowSubclass(page, PageSubclassProcedure,
                          static_cast<UINT_PTR>(index + 1), 0);
        g_pages.push_back(page);
    }

    // 1. Setup and hide — the complete first-use path is visible on one page.
    HWND setup = g_pages[0];
    HWND setupHeading = AddControl(setup, L"STATIC", L"Create and hide a vault", SS_LEFT,
                                   25, 16, 500, 30);
    SendMessageW(setupHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(setup, L"STATIC",
        L"Complete the three cards from left to right. Watch the live console below; NothingThere stops immediately if a check fails.",
        SS_LEFT, 25, 49, 1090, 24);

    AddControl(setup, L"BUTTON", L"A. Identify the correct drive", BS_GROUPBOX,
               25, 80, 345, 205);
    AddControl(setup, L"STATIC",
        L"Connect only the disposable SATA drive. Click Detect disks, enter its number above, then click Test ATA. Continue only after PASS.",
        SS_LEFT, 45, 113, 305, 88);
    AddButton(setup, L"Detect disks", 45, 220, 142, ID_LIST_DISKS);
    AddButton(setup, L"Test ATA", 202, 220, 142, ID_ATA_TEST);

    AddControl(setup, L"BUTTON", L"B. Put files into the working vault", BS_GROUPBOX,
               390, 80, 360, 205);
    AddControl(setup, L"STATIC",
        L"Create a blank .nth file, then open Hidden files to import and preview content. At this point the files are only in the local working copy—not hidden yet.",
        SS_LEFT, 410, 113, 320, 105);
    AddButton(setup, L"Create blank vault", 410, 220, 320, ID_NEW_VAULT);

    AddControl(setup, L"BUTTON", L"C. Verify, write and conceal", BS_GROUPBOX,
               770, 80, 363, 205);
    AddControl(setup, L"STATIC",
        L"Runs the boundary plan, takes the disk offline, writes and reads back every byte, then enables the temporary HPA. Do this only after adding files.",
        SS_LEFT, 790, 113, 323, 105);
    AddTallButton(setup, L"CHECK, WRITE && HIDE VAULT", 790, 215, 323,
                  ID_PREPARE_HIDE, true);

    AddControl(setup, L"BUTTON", L"Where are my files right now?", BS_GROUPBOX,
               25, 300, 1108, 70);
    AddControl(setup, L"STATIC",
        L"Before hiding: files are in the local .nth. After hiding: the same bytes are in the disk's final HPA sectors.",
        SS_LEFT, 45, 330, 1065, 28);

    // 2. Hidden files — file-manager actions and content preview are together.
    HWND vault = g_pages[1];
    HWND vaultHeading = AddControl(vault, L"STATIC", L"Files inside the concealed vault", SS_LEFT,
                                   25, 15, 550, 30);
    SendMessageW(vaultHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(vault, L"STATIC",
        L"To read an existing HPA, choose Open hidden vault. The normal NTFS disk goes offline while a verified local .nth copy is recovered.",
        SS_LEFT, 25, 48, 1090, 24);
    AddTallButton(vault, L"OPEN HIDDEN VAULT", 25, 78, 300, ID_OPEN_HIDDEN);
    AddTallButton(vault, L"SAVE CHANGES && HIDE AGAIN", 340, 78, 360,
                  ID_SAVE_AND_HIDE, true);
    AddTallButton(vault, L"VERIFY WORKING COPY", 715, 78, 300, ID_VERIFY_VAULT);

    g_vaultList = AddControl(vault, WC_LISTVIEWW, L"",
        WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
        25, 140, 650, 180, 0, WS_EX_CLIENTEDGE);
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

    AddControl(vault, L"STATIC", L"Hidden path", SS_LEFT, 695, 143, 95, 20);
    g_vaultPath = AddControl(vault, L"EDIT", L"/documents/known.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 792, 139, 335, 27,
        ID_VAULT_PATH, WS_EX_CLIENTEDGE);
    AddControl(vault, L"STATIC", L"New path", SS_LEFT, 695, 178, 95, 20);
    g_newPath = AddControl(vault, L"EDIT", L"/documents/renamed.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 792, 174, 335, 27,
        ID_NEW_PATH, WS_EX_CLIENTEDGE);
    AddControl(vault, L"STATIC", L"Source file", SS_LEFT, 695, 213, 95, 20);
    g_localFile = AddControl(vault, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 792, 209, 215, 27,
        ID_LOCAL_FILE, WS_EX_CLIENTEDGE);
    AddButton(vault, L"Browse…", 1017, 206, 110, ID_BROWSE_LOCAL);

    AddButton(vault, L"Refresh list", 695, 247, 135, ID_LIST_VAULT);
    AddButton(vault, L"View selected .txt", 840, 247, 287, ID_PREVIEW_TEXT);
    AddButton(vault, L"Create folder", 695, 283, 135, ID_MKDIR);
    AddButton(vault, L"Import / replace", 840, 283, 137, ID_IMPORT);
    AddButton(vault, L"Export copy", 987, 283, 140, ID_EXPORT);
    AddButton(vault, L"Rename", 25, 330, 150, ID_RENAME);
    AddButton(vault, L"Delete", 185, 330, 150, ID_DELETE, true);
    AddControl(vault, L"STATIC",
        L"Select a FILE, then View .txt. Verified content appears below; Export copy creates a normal Windows file.",
        SS_LEFT, 355, 332, 760, 24);

    // 3. Normal disk — clearly states what ordinary users can and cannot see.
    HWND normal = g_pages[2];
    HWND normalHeading = AddControl(normal, L"STATIC", L"Use the drive normally in Windows", SS_LEFT,
                                    25, 16, 560, 30);
    SendMessageW(normalHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(normal, L"STATIC",
        L"NothingThere first checks that ATA reports an active HPA. Only then will it bring the visible NTFS partition online and open File Explorer.",
        SS_LEFT, 25, 50, 1090, 45);
    AddTallButton(normal, L"VERIFY HPA && OPEN FILE EXPLORER", 25, 103, 520,
                  ID_VERIFY_AND_OPEN);

    AddControl(normal, L"BUTTON", L"What an ordinary Windows user sees", BS_GROUPBOX,
               25, 175, 520, 170);
    AddControl(normal, L"STATIC",
        L"• One normal NTFS drive and its ordinary files\n"
        L"• Capacity reduced by the configured HPA size\n"
        L"• A small amount used by NTFS metadata\n"
        L"• No vault drive letter and no hidden filenames",
        SS_LEFT, 48, 210, 470, 112);

    AddControl(normal, L"BUTTON", L"How to demonstrate that concealment worked", BS_GROUPBOX,
               570, 103, 558, 242);
    AddControl(normal, L"STATIC",
        L"1. The console must report HPA state: enabled.\n"
        L"2. Current sectors must be smaller than native sectors.\n"
        L"3. File Explorer must show only the reduced NTFS capacity.\n"
        L"4. Search Explorer: concealed filenames must not appear.\n"
        L"5. Open Hidden vault: the same files must appear and pass CRC.\n\n"
        L"The bytes still exist in final physical sectors; Windows cannot address them while SET MAX is active.",
        SS_LEFT, 594, 138, 510, 185);

    // Evidence and recovery — low-level controls remain available but secondary.
    HWND advanced = g_pages[3];
    HWND advancedHeading = AddControl(advanced, L"STATIC", L"Evidence and recovery controls", SS_LEFT,
                                      25, 16, 550, 30);
    SendMessageW(advancedHeading, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(advanced, L"STATIC",
        L"Inspect first. Exposing an HPA restores addressability without erasing its sectors. HPA sizes replace the current boundary—they do not stack.",
        SS_LEFT, 25, 49, 1090, 42);

    AddControl(advanced, L"BUTTON", L"1. Inspect current state (read-only)", BS_GROUPBOX,
               25, 88, 1103, 68);
    HWND inspect = AddButton(advanced, L"Inspect ATA / HPA", 45, 111, 190, ID_ATA_TEST);
    HWND plan = AddButton(advanced, L"Plan new boundary", 250, 111, 190, ID_PLAN);
    AddControl(advanced, L"STATIC",
        L"Reports current/native sectors and HPA enabled/disabled. It does not change the disk.",
        SS_LEFT, 470, 112, 630, 24);

    AddControl(advanced, L"BUTTON", L"2. Safely expose an existing HPA", BS_GROUPBOX,
               25, 163, 1103, 84);
    HWND expose = AddTallButton(advanced, L"INSPECT && EXPOSE EXISTING HPA", 45, 190, 305,
                                ID_EXPOSE_EXISTING, true);
    AddControl(advanced, L"STATIC",
        L"Confirms HPA enabled → takes disk offline → restores native capacity → verifies HPA disabled. Hidden sectors are not erased; the disk stays offline.",
        SS_LEFT, 380, 187, 720, 48);

    AddControl(advanced, L"BUTTON", L"3. Individual research controls", BS_GROUPBOX,
               25, 254, 1103, 103);
    AddButton(advanced, L"Take offline", 45, 279, 135, ID_OFFLINE);
    AddButton(advanced, L"Bring online", 192, 279, 135, ID_ONLINE);
    HWND write = AddButton(advanced, L"Write + verify", 339, 279, 145, ID_WRITE_IMAGE, true);
    HWND conceal = AddButton(advanced, L"Conceal HPA", 496, 279, 135, ID_CREATE_HPA, true);
    AddButton(advanced, L"Recover image", 643, 279, 145, ID_READ_IMAGE);
    HWND destroy = AddButton(advanced, L"Zero / destroy", 800, 279, 135, ID_DESTROY, true);
    HWND prepHelp = AddButton(advanced, L"NTFS help", 947, 279, 150, ID_SETUP_HELP);
    AddButton(advanced, L"Clear live console", 45, 319, 180, ID_CLEAR_LOG);
    AddControl(advanced, L"STATIC",
        L"Danger: never initialize, format or extend the disk while native capacity is exposed.",
        SS_LEFT, 250, 325, 820, 24);
    AddTip(inspect, L"Read-only ATA IDENTIFY, native-capacity and DCO checks. Use this first.");
    AddTip(plan, L"Read-only check of capacity, partition layout, hidden range, and 1 MiB safety gap.");
    AddTip(write, L"Writes the selected .nth image, flushes it, and compares every byte read back from the disk.");
    AddTip(conceal, L"Issues temporary ATA SET MAX and verifies reduced capacity through ATA IDENTIFY.");
    AddTip(expose, L"Guided inspection and exposure. It keeps the disk offline and does not erase the final sectors.");
    AddTip(destroy, L"Permanently zeroes and verifies the configured final range.");
    AddTip(prepHelp, L"Explains how the visible NTFS partition is prepared after the HPA is active.");

    ShowTabPage(0);

    g_locationLabel = AddControl(window, L"STATIC",
        L"FILE LOCATION: no vault loaded — create a working copy and add files before hiding.",
        SS_LEFT, 24, 621, 1165, 22);

    AddControl(window, L"BUTTON", L"Live console — current step, verification and file preview", BS_GROUPBOX,
               18, 646, 1180, 252);
    AddControl(window, L"STATIC",
        L"Read the final verdict and exit code before continuing. PASS + exit code 0 means that step was verified.",
        SS_LEFT, 36, 674, 1000, 20);
    HWND clear = AddButton(window, L"Clear", 1070, 666, 105, ID_CLEAR_LOG);
    g_output = AddControl(window, L"EDIT",
        L"READY\r\n"
        L"1. Click Detect disks and identify the disposable drive.\r\n"
        L"2. Enter its disk number and click Test ATA.\r\n"
        L"3. Follow the three cards in Setup & hide.\r\n",
        WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        36, 700, 1140, 178, ID_OUTPUT, WS_EX_CLIENTEDGE);
    AddTip(clear, L"Clears only this on-screen console. nothingthere-gui.log is preserved.");
    g_status = AddControl(window, L"STATIC",
        L"Ready — start with Detect disks", SS_LEFT,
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
            if (LOWORD(wParam) == ID_IMAGE && HIWORD(wParam) == EN_CHANGE) {
                if (g_vaultList) ListView_DeleteAllItems(g_vaultList);
                if (g_vaultPath) SetText(g_vaultPath, L"");
                if (g_newPath) SetText(g_newPath, L"");
                if (g_localFile) SetText(g_localFile, L"");
            } else if (HIWORD(wParam) == BN_CLICKED) {
                HandleCommand(window, LOWORD(wParam));
            }
            return 0;
        case WM_NOTIFY: {
            const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
            if (notification && notification->hwndFrom == g_tabs &&
                notification->code == TCN_SELCHANGE) {
                const int selectedTab = TabCtrl_GetCurSel(g_tabs);
                if (g_currentTab == 1 && selectedTab != 1) {
                    SetText(g_output,
                        L"Hidden-file preview cleared when you left the Hidden files tab.\r\n"
                        L"The full command record remains in nothingthere-gui.log.\r\n");
                    SetText(g_vaultPath, L"");
                    SetText(g_newPath, L"");
                    SetText(g_localFile, L"");
                }
                g_currentTab = selectedTab;
                ShowTabPage(selectedTab);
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
        case kTaskComplete: {
            std::unique_ptr<TaskResult> result(
                reinterpret_cast<TaskResult*>(lParam));
            const std::wstring output = Utf8ToWide(result->output);
            if (result->exitCode == 0) CaptureAtaSerial(output);
            if (result->exitCode == 0) UpdateModeStatus(output);
            if (result->parseVaultList && result->exitCode == 0)
                PopulateVaultList(output);
            if (result->parseVaultList && result->exitCode != 0 && g_vaultList)
                ListView_DeleteAllItems(g_vaultList);
            if (result->exitCode == 0 &&
                result->display.rfind(L"Create vault ", 0) == 0) {
                SetText(g_locationLabel,
                    L"FILE LOCATION: local working copy only — add and preview files; nothing has been written to the HPA yet.");
            }
            AppendLog(output);
            const std::wstring conclusion = L"\r\n[exit code " +
                std::to_wstring(result->exitCode) + L"]\r\n";
            AppendLog(conclusion);
            WriteAuditLog(result->display + L"\r\n" + output + conclusion);
            SetBusy(false, result->exitCode == 0 ? L"Completed successfully" :
                                                   L"Operation failed — inspect output");
            if (result->exitCode == 0 &&
                result->display.find(L"View concealed text file") != std::wstring::npos) {
                SetText(g_status,
                    L"Text content displayed below — CRC-32 was verified before preview");
            }
            if (result->exitCode != 0) {
                ResetGuided();
                if (result->exitCode == 37 &&
                    result->display.find(L"validate the HPA boundary") != std::wstring::npos) {
                    SetText(g_status, L"Existing HPA detected — inspect and expose it before replacing the vault");
                    SetText(g_locationLabel,
                        L"EXISTING HPA DETECTED — use Evidence & recovery → Inspect and expose existing HPA; sizes do not stack.");
                    MessageBoxW(window,
                        L"The disk already has an active capacity restriction, so NothingThere refused to create another HPA on top of it.\n\n"
                        L"Open Evidence & recovery and choose 'INSPECT && EXPOSE EXISTING HPA'. This does not erase the hidden sectors and keeps the disk offline. Then recover the old vault or return to Setup & hide to replace it.\n\n"
                        L"HPA sizes do not stack: 64 MiB followed by 64 MiB is still one 64 MiB boundary, not 128 MiB.",
                        L"Existing HPA detected", MB_OK | MB_ICONWARNING);
                } else {
                    MessageBoxW(window, L"The operation did not complete successfully. Inspect the output panel before continuing.",
                                L"NothingThere", MB_OK | MB_ICONWARNING);
                }
            } else if (g_guided.flow != GuidedFlow::None) {
                ContinueGuided(window, output);
            }
            return 0;
        }
        case WM_CLOSE:
            if (g_busy) {
                MessageBoxW(window, L"Wait for the current operation to finish before closing.",
                            L"NothingThere", MB_OK | MB_ICONINFORMATION);
                return 0;
            }
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            if (g_font) DeleteObject(g_font);
            if (g_titleFont) DeleteObject(g_titleFont);
            if (g_headingFont) DeleteObject(g_headingFont);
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
        L"NothingThere — Normal Disk + Hidden HPA Vault",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 1235, 985, nullptr, nullptr, instance, nullptr);
    if (!window) return 2;
    ShowWindow(window, showCommand);
    UpdateWindow(window);

    if (!IsAdministrator()) {
        MessageBoxW(window,
            L"The GUI is not elevated. Filesystem-image functions will work, but physical-disk and HPA operations require Run as administrator.",
            L"Administrator access required for hardware", MB_OK | MB_ICONWARNING);
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}
