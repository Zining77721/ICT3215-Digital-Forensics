#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include "numeric_edit.h"
#include "editor_resource.h"
#include "text_document.h"
#include "sensitive_edit.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

namespace {

constexpr UINT kTaskComplete = WM_APP + 1;
constexpr UINT kWaitReconnect = WM_APP + 2;
constexpr UINT kResumeSession = WM_APP + 3;
constexpr UINT_PTR kVaultMoveTimer = 0x4e5448;
constexpr int kAppIconResource = 101;

enum ControlId {
    ID_HEADER = 90,
    ID_DISK = 100,
    ID_SERIAL,
    ID_SIZE,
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
    ID_CLEAR_LOG,
    ID_HELP,
    ID_OPEN_HIDDEN,
    ID_SAVE_AND_HIDE,
    ID_ONLINE,
    ID_SETUP_HELP,
    ID_PREVIEW_TEXT,
    ID_TABS,
    ID_EXPORT_ZIP,
    ID_CREATE_TRIPWIRE,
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
    nthmem::String standardInput;
    std::string sessionTarget;
    std::wstring resumeCommand;
    nthmem::String resumeInput;
    bool parseVaultList{};
    bool refreshVault{};
    bool directSource{};
    std::wstring selectionAfterChange;
    std::wstring renamedFrom;
    bool parseDiskList{};
};

struct TaskResult {
    DWORD exitCode{1};
    std::wstring display;
    nthmem::String output;
    nthmem::String recoveryLog;
    bool parseVaultList{};
    bool refreshVault{};
    bool directSource{};
    std::wstring selectionAfterChange;
    std::wstring renamedFrom;
    bool parseDiskList{};
};

struct DiskChoice {
    unsigned int number{};
    std::wstring label;
    std::wstring identity;
};

struct VaultEntry {
    std::wstring path;
    std::wstring type;
    std::wstring size;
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
HWND g_output{};
HWND g_status{};
HWND g_vaultList{};
HWND g_tooltip{};
HWND g_tabs{};
HWND g_textEditor{};
constexpr wchar_t kOpenText[] = L"Open HPA text editor";
constexpr wchar_t kSaveText[] = L"Save HPA text file";
HWND g_locationLabel{};
HWND g_mainWindow{};
HWND g_settingsGroup{}, g_consoleGroup{}, g_capacityGroup{}, g_recoveryGroup{};
constexpr int kMinimumClientWidth = 1216;
constexpr int kMinimumClientHeight = 680;
bool g_fullscreen{};
WINDOWPLACEMENT g_windowedPlacement{sizeof(WINDOWPLACEMENT)};
LONG_PTR g_windowedStyle{};
bool g_busy{};
bool g_direct{};
bool g_closePending{};
bool g_reconnectPending{};
bool g_sessionStale{};
std::wstring g_directDisk, g_directSize, g_directSerial;
std::wstring g_sessionTarget;
std::wstring g_inlineRenamePath;
std::wstring g_selectionAfterRefresh;
std::wstring g_vaultMoveSource;
std::vector<VaultEntry> g_vaultEntries;
std::map<std::wstring, std::vector<std::size_t>> g_vaultChildren;
std::set<std::wstring> g_expandedVaultFolders;
int g_currentTab{};
std::vector<HWND> g_actionButtons;
std::vector<HWND> g_pages;
GuidedState g_guided;
std::vector<DiskChoice> g_diskChoices;
nthmem::Bytes g_vaultPassword;
bool g_legacyNoPassword{};

void ClearVaultPassword() {
    if (!g_vaultPassword.empty()) SecureZeroMemory(g_vaultPassword.data(), g_vaultPassword.size());
    g_vaultPassword.clear();
    g_vaultPassword.shrink_to_fit();
    g_legacyNoPassword = false;
}

nthmem::String Utf8Secret(std::wstring_view value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    nthmem::String result(static_cast<std::size_t>(size), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), result.data(), size, nullptr, nullptr)) return {};
    return result;
}

nthmem::String FramePassword(const nthmem::Bytes& password, std::string_view payload = {}) {
    if (password.empty()) return {};
    nthmem::String input = "NTHPASS1 " + std::to_string(password.size()) + "\n";
    input.append(reinterpret_cast<const char*>(password.data()), password.size());
    input += payload;
    return input;
}

nthmem::String PasswordFramedInput(std::string_view payload = {}) {
    return FramePassword(g_vaultPassword, payload);
}

nthmem::String PasswordLineInput() {
    if (g_vaultPassword.empty()) return g_legacyNoPassword ? "\n" : "";
    nthmem::String input(std::string_view(reinterpret_cast<const char*>(g_vaultPassword.data()), g_vaultPassword.size()));
    input.push_back('\n');
    return input;
}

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

nthmem::WideString GetSensitiveText(HWND control) {
    const int length = GetWindowTextLengthW(control);
    nthmem::WideString value(static_cast<std::size_t>(length) + 1, L'\0');
    if (length) GetWindowTextW(control, value.data(), length + 1);
    value.resize(static_cast<std::size_t>(length));
    return value;
}

std::wstring SelectedDiskNumber() {
    const auto selected = SendMessageW(g_disk, CB_GETCURSEL, 0, 0);
    if (selected == CB_ERR) return {};
    const auto number = SendMessageW(g_disk, CB_GETITEMDATA, selected, 0);
    if (number < 0 || number > 63) return {};
    return std::to_wstring(number);
}

void AddDiskChoice(const DiskChoice& disk, bool select) {
    const auto row = SendMessageW(g_disk, CB_ADDSTRING, 0,
                                  reinterpret_cast<LPARAM>(disk.label.c_str()));
    if (row == CB_ERR || row == CB_ERRSPACE) return;
    SendMessageW(g_disk, CB_SETITEMDATA, row, disk.number);
    g_diskChoices.push_back(disk);
    if (select) SendMessageW(g_disk, CB_SETCURSEL, row, 0);
}

std::vector<DiskChoice> ParseDiskChoices(const std::wstring& output) {
    // Read the three-line records emitted by nothingthere.exe --list. Only
    // detection results reach this parser, never file previews or ATA output.
    std::vector<DiskChoice> disks;
    std::array<bool, 64> seen{};
    std::wistringstream lines(output);
    auto readLine = [&](std::wstring& line) {
        if (!std::getline(lines, line)) return false;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        return true;
    };
    std::wstring header, description, serial;
    const std::wstring prefix = L"PhysicalDrive";
    while (readLine(header)) {
        if (header.rfind(prefix, 0) != 0) continue;
        const auto end = header.find(L"  bus=", prefix.size());
        if (end == std::wstring::npos) return {};
        const auto number = header.substr(prefix.size(), end - prefix.size());
        if (number.empty() || number.size() > 2 ||
            number.find_first_not_of(L"0123456789") != std::wstring::npos) return {};
        const auto disk = static_cast<unsigned int>(std::stoi(number));
        if (disk > 63 || seen[disk]) return {};
        if (!readLine(description) || description.rfind(L"  vendor=", 0) != 0 ||
            !readLine(serial) || serial.rfind(L"  serial=", 0) != 0) return {};
        const auto product = description.find(L"  product=");
        const auto revision = description.find(L"  revision=", product);
        if (product == std::wstring::npos || revision == std::wstring::npos) return {};
        seen[disk] = true;
        disks.push_back({disk, header + L" | " +
            description.substr(product + 10, revision - product - 10) + L" | " + serial.substr(2),
            description + L"\n" + serial});
    }
    return disks;
}

void PopulateDiskChoices(const std::wstring& output) {
    const auto previous = SelectedDiskNumber();
    std::wstring identity;
    for (const auto& disk : g_diskChoices)
        if (std::to_wstring(disk.number) == previous) identity = disk.identity;
    const auto disks = ParseDiskChoices(output);
    SendMessageW(g_disk, CB_RESETCONTENT, 0, 0);
    g_diskChoices.clear();
    for (const auto& disk : disks)
        AddDiskChoice(disk, std::to_wstring(disk.number) == previous &&
            !identity.empty() && disk.identity == identity);
    // Re-enumeration can replace or renumber devices. Recheck ATA identity
    // before starting a new session; recovery keeps its pinned serial.
    if (!g_direct && !g_closePending && !g_sessionStale) SetText(g_serial, L"");
}

void SelectWorkflowDisk(unsigned int number) {
    const auto count = SendMessageW(g_disk, CB_GETCOUNT, 0, 0);
    for (LRESULT row = 0; row < count; ++row) {
        if (SendMessageW(g_disk, CB_GETITEMDATA, row, 0) == number) {
            SendMessageW(g_disk, CB_SETCURSEL, row, 0);
            return;
        }
    }
    // A workflow can re-identify a reconnected drive under a new number.
    AddDiskChoice({number, L"PhysicalDrive" + std::to_wstring(number) +
        L" (verified by disk workflow)", {}}, true);
}

void FillBytesColumn(HWND list) {
    if (list && Header_GetItemCount(ListView_GetHeader(list)) == 3)
        ListView_SetColumnWidth(list, 2, LVSCW_AUTOSIZE_USEHEADER);
}

void CancelVaultMove() {
    g_vaultMoveSource.clear();
    if (g_vaultList) {
        KillTimer(g_vaultList, kVaultMoveTimer);
        ListView_SetItemState(g_vaultList, -1, 0, LVIS_DROPHILITED);
        if (GetCapture() == g_vaultList) ReleaseCapture();
    }
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
}

void CancelInlineRename() {
    g_inlineRenamePath.clear();
    if (g_vaultList && IsWindow(g_vaultList) && ListView_GetEditControl(g_vaultList))
        ListView_EditLabel(g_vaultList, -1);
}

void ClearVaultUi() {
    CancelVaultMove();
    CancelInlineRename();
    if (g_vaultList) {
        ListView_DeleteAllItems(g_vaultList);
        FillBytesColumn(g_vaultList);
    }
    g_selectionAfterRefresh.clear();
    g_vaultEntries.clear();
    g_vaultChildren.clear();
    g_expandedVaultFolders.clear();
}

bool IsActionAvailable(int id) {
    if (g_busy) return false;
    switch (id) {
        case ID_NEW_VAULT:
        case ID_PLAN:
        case ID_CREATE_HPA:
        case ID_ONLINE:
            return !g_direct && !g_closePending && !g_sessionStale;
        case ID_OPEN_HIDDEN:
            return !g_direct;
        case ID_SAVE_AND_HIDE:
            // A failed close or lost session still needs a recovery path.
            return g_direct || g_closePending || g_sessionStale;
        case ID_VERIFY_VAULT:
        case ID_PREVIEW_TEXT:
        case ID_MKDIR:
        case ID_IMPORT:
        case ID_EXPORT:
        case ID_EXPORT_ZIP:
        case ID_RENAME:
        case ID_DELETE:
            return g_direct && !g_closePending && !g_sessionStale;
        default:
            return true;
    }
}

void RefreshControlAvailability() {
    for (HWND button : g_actionButtons)
        EnableWindow(button, IsActionAvailable(GetDlgCtrlID(button)));
    EnableWindow(g_disk, !g_busy && !g_direct && (!g_closePending || g_reconnectPending || g_sessionStale));
    EnableWindow(g_size, !g_busy && !g_direct && !g_closePending && !g_sessionStale);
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
        g_sessionTarget.clear();
        CancelVaultMove();
        CancelInlineRename();
        SetText(g_sessionLabel, L"No HPA files open");
    }
    RefreshControlAvailability();
}

bool StartsNewConsoleRound(int id) {
    return id != ID_IMPORT && id != ID_HELP &&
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

std::wstring Utf8ToWide(std::string_view text) {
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
    if (busy) CancelVaultMove();
    if (busy && !g_inlineRenamePath.empty()) CancelInlineRename();
    RefreshControlAvailability();
    SetText(g_status, status);
}

void RunTaskProcess(const Task& task, TaskResult& result) {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE outputRead = nullptr;
    HANDLE outputWrite = nullptr;
    HANDLE inputRead = nullptr;
    HANDLE inputWrite = nullptr;
    if (!CreatePipe(&outputRead, &outputWrite, &security, 0) ||
        !SetHandleInformation(outputRead, HANDLE_FLAG_INHERIT, 0) ||
        !CreatePipe(&inputRead, &inputWrite, &security, 0) ||
        !SetHandleInformation(inputWrite, HANDLE_FLAG_INHERIT, 0)) {
        result.output = "Could not create process pipes.\r\n";
        return;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = outputWrite;
    startup.hStdError = outputWrite;
    startup.hStdInput = inputRead;
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutableCommand(task.command.begin(), task.command.end());
    mutableCommand.push_back(L'\0');
    const std::wstring workingDirectory = AppDirectory();
    const BOOL created = CreateProcessW(
        nullptr, mutableCommand.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
        nullptr, workingDirectory.c_str(), &startup, &process);
    CloseHandle(outputWrite);
    CloseHandle(inputRead);
    if (!created) {
        result.output = "Could not start command. Windows error " +
                         std::to_string(GetLastError()) + "\r\n";
        CloseHandle(outputRead);
        CloseHandle(inputWrite);
        return;
    }

    if (!task.standardInput.empty()) {
        DWORD written = 0;
        WriteFile(inputWrite, task.standardInput.data(),
                  static_cast<DWORD>(task.standardInput.size()), &written, nullptr);
    }
    CloseHandle(inputWrite);

    std::array<char, 4096> buffer{};
    nthmem::ScopedWipe wipePipeBuffer(buffer);
    DWORD read = 0;
    bool reconnectNoticeSent=false;
    while (ReadFile(outputRead, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &read, nullptr) && read != 0) {
        result.output.append(buffer.data(), read);
        if (!reconnectNoticeSent && task.display.rfind(L"Disk workflow:",0) == 0 &&
            result.output.find("\nNTH_WAIT_RECONNECT") != std::string::npos) {
            PostMessageW(task.window,kWaitReconnect,0,0);
            reconnectNoticeSent=true;
        }
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    GetExitCodeProcess(process.hProcess, &result.exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(outputRead);
}

bool HasOutputLine(std::string_view output, std::string_view line) {
    while (!output.empty()) {
        const auto end = output.find('\n');
        auto candidate = output.substr(0, end);
        if (!candidate.empty() && candidate.back() == '\r') candidate.remove_suffix(1);
        if (candidate == line) return true;
        if (end == std::string_view::npos) break;
        output.remove_prefix(end + 1);
    }
    return false;
}

bool CanResumeFileOperation(const Task& task, const TaskResult& failed) {
    // Only the physical source guard emits these markers, before file I/O.
    const bool zip = task.display == L"Export all HPA files as private 7z";
    return task.directSource && !task.resumeCommand.empty() &&
           (zip ? failed.exitCode == 1 : failed.exitCode == 2) &&
           HasOutputLine(failed.output, "NTH_SESSION_NEEDS_OPEN") &&
           HasOutputLine(failed.output, "NTH_DIRECT_SESSION_INVALID") &&
           !HasOutputLine(failed.output, "NTH_STORE_REOPEN_REQUIRED");
}

template<class RunProcess>
void RunWithSessionRecovery(const Task& task, TaskResult& result, RunProcess run) {
    run(task, result);
    if (CanResumeFileOperation(task, result)) {
        if (task.window) PostMessageW(task.window, kResumeSession, 0, 0);
        Task reopen;
        reopen.command = task.resumeCommand;
        reopen.standardInput = task.resumeInput;
        TaskResult verified;
        run(reopen, verified);
        result.recoveryLog = result.output;
        result.recoveryLog += "\r\nReopening the idle HPA session.\r\n";
        result.recoveryLog += verified.output.view();
        if (verified.exitCode == 0 && HasOutputLine(verified.output, "NTH_SESSION_TARGET " + task.sessionTarget)) {
            // Reuse the original arguments and stdin (including any text draft).
            // The repeated source guard still has to pass before the operation starts.
            result.output.clear();
            result.exitCode = 1;
            run(task, result);
        } else {
            result.recoveryLog += "\r\nSession recovery failed verification. The requested operation was not retried.\r\n";
        }
    }
}

DWORD WINAPI TaskThread(void* parameter) {
    std::unique_ptr<Task> task(static_cast<Task*>(parameter));
    auto result = std::make_unique<TaskResult>();
    result->display = task->display;
    result->parseVaultList = task->parseVaultList;
    result->refreshVault = task->refreshVault;
    result->directSource = task->directSource;
    result->selectionAfterChange = task->selectionAfterChange;
    result->renamedFrom = task->renamedFrom;
    result->parseDiskList = task->parseDiskList;
    RunWithSessionRecovery(*task, *result, RunTaskProcess);
    if (PostMessageW(task->window, kTaskComplete, 0, reinterpret_cast<LPARAM>(result.get())))
        result.release();
    return 0;
}

struct UnlockSettings {
    unsigned maxAttempts{};
    unsigned attemptWindowMinutes{};
    unsigned lockoutMinutes{};
};

std::wstring WorkflowCommand(const std::wstring& action, const std::wstring& disk,
                             const std::wstring& size, const std::wstring& serial,
                             const std::wstring& resumeTarget = {}, UnlockSettings unlock = {},
                             unsigned tripwireMinutes = 0, const std::wstring& tripwireTarget = {});

void RunAsync(HWND window, const std::wstring& command,
              const std::wstring& display, std::string_view input = {},
              bool parseVaultList = false, bool refreshVault = false, bool directSource = false,
              const std::wstring& selectionAfterChange = {}, bool parseDiskList = false,
              const std::wstring& renamedFrom = {}) {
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
    if (directSource && g_direct && !g_sessionTarget.empty()) {
        task->sessionTarget = NarrowAscii(g_sessionTarget);
        task->resumeCommand = WorkflowCommand(L"Open", g_directDisk, g_directSize, g_directSerial, g_sessionTarget);
        task->resumeInput = PasswordLineInput();
    }
    task->selectionAfterChange = selectionAfterChange;
    task->renamedFrom = renamedFrom;
    task->parseDiskList = parseDiskList;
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
               int id, bool dangerous = false, int height = 32) {
    HWND button = AddControl(parent, L"BUTTON", text,
                             WS_TABSTOP | BS_PUSHBUTTON | BS_FLAT, x, y, width, height, id);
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

void HandleVaultFileDrop(HWND window, HDROP drop);
void UpdateVaultMove(POINT point);
void FinishVaultMove(HWND window, POINT point);
void ScrollVaultMove();

LRESULT CALLBACK FileListSizingProcedure(HWND control, UINT message, WPARAM wParam,
                                         LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    if (!g_vaultMoveSource.empty()) {
        const POINT point{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        if (message == WM_MOUSEMOVE) { UpdateVaultMove(point); return 0; }
        if (message == WM_LBUTTONUP) {
            FinishVaultMove(GetAncestor(control, GA_ROOT), point);
            return 0;
        }
        if (message == WM_TIMER && wParam == kVaultMoveTimer) { ScrollVaultMove(); return 0; }
        if (message == WM_CANCELMODE || message == WM_CAPTURECHANGED || message == WM_RBUTTONDOWN ||
            (message == WM_KEYDOWN && wParam == VK_ESCAPE)) {
            CancelVaultMove();
            SetText(g_status, L"Move cancelled");
            return 0;
        }
    }
    if (message == WM_DROPFILES) {
        HandleVaultFileDrop(GetAncestor(control, GA_ROOT), reinterpret_cast<HDROP>(wParam));
        return 0;
    }
    const LRESULT result = DefSubclassProc(control, message, wParam, lParam);
    if (message == WM_SIZE) FillBytesColumn(control);
    if (message == WM_NOTIFY) {
        const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
        if (notification && notification->hwndFrom == ListView_GetHeader(control) &&
            (notification->code == HDN_ENDTRACKW || notification->code == HDN_ENDTRACKA))
            FillBytesColumn(control);
    }
    if (message == WM_NCDESTROY) {
        CancelVaultMove();
        RemoveWindowSubclass(control, FileListSizingProcedure, id);
    }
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

std::wstring ReadSessionTarget(std::string_view output) {
    std::istringstream lines{std::string(output)};
    std::string line, found;
    const std::string prefix = "NTH_SESSION_TARGET ";
    while (std::getline(lines, line)) {
        if (line.rfind(prefix, 0) != 0) continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto value = line.substr(prefix.size());
        if (!found.empty() || value.size() != 64 || value.find_first_not_of("0123456789ABCDEF") != std::string::npos) return {};
        found = value;
    }
    return std::wstring(found.begin(), found.end());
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
        else if (directFailure && line == L"NTH_STORE_REOPEN_REQUIRED")
            line = L"Storage write interrupted — reopen HPA files and check the committed result before retrying.";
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

bool StoreWriteNeedsReopen(const TaskResult& result, const std::wstring& output) {
    if (!result.directSource || result.exitCode == 0 || !result.refreshVault) return false;
    std::wistringstream lines(output);
    std::wstring line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line == L"NTH_STORE_REOPEN_REQUIRED") return true;
    }
    return false;
}

void EndStaleDirectSession(bool interruptedWrite = false) {
    g_sessionStale = true;
    SetDirectMode(false);
    ClearVaultUi();
    SetText(g_sessionLabel, L"HPA files closed — reopen required");
    SetText(g_locationLabel, interruptedWrite ? L"Write interrupted — the disk may still be exposed" :
            L"Editing session no longer verified");
    SetText(g_status, interruptedWrite ? L"Open HPA files and check the committed result before retrying" :
            L"Detect and select the reconnected disk, then use Open HPA files");
}

bool RequireDiskNumber(HWND window, std::wstring& disk) {
    disk = SelectedDiskNumber();
    if (!disk.empty()) return true;
    MessageBoxW(window,
        L"Use Detect disks, then select a drive from the disk dropdown.\n\n"
        L"Verify its model and size before continuing.",
        L"Select a disk", MB_OK | MB_ICONWARNING);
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

std::optional<std::wstring> ChooseImportFile(HWND window) {
    return ChooseFile(window, false, L"Import file", L"All files\0*.*\0Text files (*.txt)\0*.txt\0");
}

using ImportFilePicker = decltype(&ChooseImportFile);

bool Confirm(HWND window, const wchar_t* title, const std::wstring& message) {
    return MessageBoxW(window, message.c_str(), title,
                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

struct PasswordDialogState {
    bool creating{};
    nthmem::Bytes password;
    bool legacyNoPassword{};
    UnlockSettings unlock;
};

int VaultPasswordDialogResource(bool creating) {
    return creating ? IDD_CREATE_VAULT_PASSWORD : IDD_VAULT_PASSWORD;
}

INT_PTR CALLBACK PasswordDialogProcedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<PasswordDialogState*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
        state = reinterpret_cast<PasswordDialogState*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SendDlgItemMessageW(dialog, IDC_VAULT_PASSWORD, EM_SETLIMITTEXT, 128, 0);
        if (state->creating) {
            SendDlgItemMessageW(dialog, IDC_VAULT_PASSWORD_CONFIRM, EM_SETLIMITTEXT, 128, 0);
            nthgui::AttachNumericEdit(GetDlgItem(dialog, IDC_VAULT_MAX_ATTEMPTS));
            nthgui::AttachNumericEdit(GetDlgItem(dialog, IDC_VAULT_ATTEMPT_WINDOW));
            nthgui::AttachNumericEdit(GetDlgItem(dialog, IDC_VAULT_LOCKOUT_MINUTES));
        }
        SetFocus(GetDlgItem(dialog, IDC_VAULT_PASSWORD));
        return FALSE;
    }
    if (!state) return FALSE;
    if (message == WM_COMMAND && LOWORD(wParam) == IDOK) {
        if (state->creating && GetWindowTextLengthW(GetDlgItem(dialog, IDC_VAULT_MAX_ATTEMPTS))) {
            BOOL attemptsValid{}, windowValid{}, minutesValid{};
            const UINT attempts = GetDlgItemInt(dialog, IDC_VAULT_MAX_ATTEMPTS, &attemptsValid, FALSE);
            const UINT window = GetDlgItemInt(dialog, IDC_VAULT_ATTEMPT_WINDOW, &windowValid, FALSE);
            const UINT minutes = GetDlgItemInt(dialog, IDC_VAULT_LOCKOUT_MINUTES, &minutesValid, FALSE);
            if (!attemptsValid || attempts < 1 || attempts > 999 ||
                !windowValid || window < 1 || window > 10080 ||
                !minutesValid || minutes < 1 || minutes > 10080) {
                MessageBoxW(dialog, L"Enter 1–999 failed attempts. Set both the attempt window and lockout duration to 1–10,080 minutes. Leave max attempts blank for unlimited retries.",
                    L"Check retry settings", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            state->unlock = {attempts, window, minutes};
        } else {
            state->unlock = {};
        }
        auto password = GetSensitiveText(GetDlgItem(dialog, IDC_VAULT_PASSWORD));
        auto confirmation = GetSensitiveText(GetDlgItem(dialog, IDC_VAULT_PASSWORD_CONFIRM));
        if (!state->creating && password.empty()) {
            state->legacyNoPassword = true;
            SetWindowTextW(GetDlgItem(dialog, IDC_VAULT_PASSWORD), L"");
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (password.size() < 12) {
            MessageBoxW(dialog, L"Use a password of at least 12 characters.",
                L"Password too short", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        if (std::any_of(password.begin(), password.end(), [](wchar_t character) {
                return character < L' ' || character > L'~';
            })) {
            MessageBoxW(dialog, L"Use printable English/ASCII characters only in this version.",
                L"Unsupported password character", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        if (state->creating && password.view() != confirmation.view()) {
            MessageBoxW(dialog, L"The passwords do not match.",
                L"Password mismatch", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        auto utf8 = Utf8Secret(password.view());
        if (utf8.size() < 12 || utf8.size() > 1024) {
            if (!utf8.empty()) SecureZeroMemory(utf8.data(), utf8.size());
            MessageBoxW(dialog, L"The password could not be encoded securely.",
                L"Invalid password", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        state->password.assign(utf8.begin(), utf8.end());
        SecureZeroMemory(utf8.data(), utf8.size());
        SetWindowTextW(GetDlgItem(dialog, IDC_VAULT_PASSWORD), L"");
        SetWindowTextW(GetDlgItem(dialog, IDC_VAULT_PASSWORD_CONFIRM), L"");
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == IDCANCEL)) {
        SetWindowTextW(GetDlgItem(dialog, IDC_VAULT_PASSWORD), L"");
        SetWindowTextW(GetDlgItem(dialog, IDC_VAULT_PASSWORD_CONFIRM), L"");
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

bool PromptVaultPassword(HWND window, bool creating, UnlockSettings* unlock = nullptr) {
    PasswordDialogState state{creating};
    if (DialogBoxParamW(g_instance, MAKEINTRESOURCEW(VaultPasswordDialogResource(creating)), window,
            PasswordDialogProcedure, reinterpret_cast<LPARAM>(&state)) != IDOK) return false;
    ClearVaultPassword();
    g_vaultPassword = std::move(state.password);
    g_legacyNoPassword = state.legacyNoPassword;
    if (unlock) *unlock = state.unlock;
    return !g_vaultPassword.empty() || g_legacyNoPassword;
}

struct TripwireDemo {
    std::wstring image, source, vaultPath;
};

INT_PTR CALLBACK TripwireDemoProcedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetDlgItemTextW(dialog, IDC_TRIPWIRE_PATH, L"/my-bait.txt");
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    const int id = LOWORD(wParam);
    if (id == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (id == IDC_TRIPWIRE_BROWSE_IMAGE || id == IDC_TRIPWIRE_BROWSE_SOURCE) {
        const bool image = id == IDC_TRIPWIRE_BROWSE_IMAGE;
        const auto file = image ? ChooseFile(dialog, false, L"Choose a disposable vault image",
            L"NothingThere images (*.nth;*.img)\0*.nth;*.img\0All files\0*.*\0") : ChooseImportFile(dialog);
        if (file) SetDlgItemTextW(dialog, image ? IDC_TRIPWIRE_IMAGE : IDC_TRIPWIRE_SOURCE, file->c_str());
        return TRUE;
    }
    if (id != IDOK && id != IDC_TRIPWIRE_SIMULATE) return FALSE;
    auto& demo = *reinterpret_cast<TripwireDemo*>(GetWindowLongPtrW(dialog, DWLP_USER));
    demo.image = GetText(GetDlgItem(dialog, IDC_TRIPWIRE_IMAGE));
    demo.source = GetText(GetDlgItem(dialog, IDC_TRIPWIRE_SOURCE));
    demo.vaultPath = GetText(GetDlgItem(dialog, IDC_TRIPWIRE_PATH));
    if (demo.image.empty() || demo.vaultPath.empty() || (id == IDOK && demo.source.empty())) {
        MessageBoxW(dialog, L"Choose a vault image and enter the bait's path. For Create bait, also choose a source file.",
            L"Tripwire image demo", MB_OK | MB_ICONWARNING);
        return TRUE;
    }
    EndDialog(dialog, id);
    return TRUE;
}

void RunTripwireDemo(HWND window) {
    TripwireDemo demo;
    const auto choice = DialogBoxParamW(g_instance, MAKEINTRESOURCEW(IDD_TRIPWIRE_DEMO), window,
        TripwireDemoProcedure, reinterpret_cast<LPARAM>(&demo));
    if (choice != IDOK && choice != IDC_TRIPWIRE_SIMULATE) return;
    PasswordDialogState password{};
    if (DialogBoxParamW(g_instance, MAKEINTRESOURCEW(VaultPasswordDialogResource(false)), window,
        PasswordDialogProcedure, reinterpret_cast<LPARAM>(&password)) != IDOK) return;
    std::vector<std::wstring> args;
    if (!password.password.empty()) args.push_back(L"--password-stdin");
    const bool creating = choice == IDOK;
    args.push_back(creating ? L"create-tripwire" : L"simulate-tripwire");
    args.push_back(demo.image);
    if (creating) args.push_back(demo.source);
    args.push_back(demo.vaultPath);
    RunAsync(window, BuildCommand(ToolPath(L"nothingthere-store.exe"), args),
        creating ? L"Create bait file in image" : L"Simulate tripwire on image", FramePassword(password.password));
}

INT_PTR CALLBACK TripwireDurationProcedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        nthgui::AttachNumericEdit(GetDlgItem(dialog, IDC_TRIPWIRE_DURATION));
        SetFocus(GetDlgItem(dialog, IDC_TRIPWIRE_DURATION));
        return FALSE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wParam) == IDCANCEL) { EndDialog(dialog, 0); return TRUE; }
    if (LOWORD(wParam) != IDOK) return FALSE;
    BOOL valid{};
    const UINT minutes = GetDlgItemInt(dialog, IDC_TRIPWIRE_DURATION, &valid, FALSE);
    if (!valid || minutes < 1 || minutes > 10080) {
        MessageBoxW(dialog, L"Enter a lockout duration from 1 to 10,080 minutes.",
            L"Create tripwire file", MB_OK | MB_ICONWARNING);
        return TRUE;
    }
    *reinterpret_cast<unsigned*>(GetWindowLongPtrW(dialog, DWLP_USER)) = minutes;
    EndDialog(dialog, IDOK);
    return TRUE;
}

void RunHardware(HWND window, const std::vector<std::wstring>& arguments,
                 const std::wstring& display, std::string_view input = {}) {
    const auto executable = ToolPath(L"nothingthere.exe");
    RunAsync(window, BuildCommand(executable, arguments), display, input);
}

void RunStoreTask(HWND window, const std::vector<std::wstring>& arguments,
                  const std::wstring& display, bool parseVaultList, std::string_view input) {
    if (!g_direct || arguments.empty()) {
        MessageBoxW(window, L"Open HPA files or prepare HPA storage before managing files.",
                    L"No HPA files open", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (g_vaultPassword.empty() && !g_legacyNoPassword) {
        MessageBoxW(window, L"The HPA session is locked. Open HPA files and enter its password, or leave it blank only for a legacy unencrypted vault.",
                    L"Password required", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::vector<std::wstring> actual{g_legacyNoPassword ? L"--legacy-no-password" : L"--password-stdin",
                                    L"--disk", g_directDisk, L"--size-mib", g_directSize,
                                    L"--serial", g_directSerial};
    actual.insert(actual.end(), arguments.begin(), arguments.end());
    const auto& operation = arguments.front();
    const bool changesContents = operation == L"mkdir" || operation == L"put" || operation == L"put-many" ||
        operation == L"rename" || operation == L"delete" || operation == L"save-text" || operation == L"create-lock-tripwire";
    const bool editorOperation = operation == L"edit-text" || operation == L"save-text";
    const nthmem::String framed = g_legacyNoPassword ? nthmem::String(input) : PasswordFramedInput(input);
    RunAsync(window, BuildCommand(ToolPath(L"nothingthere-store.exe"), actual),
             display, framed, parseVaultList, changesContents, true,
             editorOperation ? arguments.at(1) :
                 operation == L"create-lock-tripwire" ||
                 ((operation == L"rename" || operation == L"put") && arguments.size() == 3) ? arguments[2] : L"",
             false, operation == L"rename" && arguments.size() == 3 ? arguments[1] : L"");
}

void RunStore(HWND window, const std::vector<std::wstring>& arguments,
              const std::wstring& display, bool parseVaultList = false) {
    RunStoreTask(window, arguments, display, parseVaultList, {});
}

INT_PTR CALLBACK TextEditorProcedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* document = reinterpret_cast<TextDocument*>(GetWindowLongPtrW(dialog, DWLP_USER));
    const HWND body = GetDlgItem(dialog, IDC_TEXT_BODY);
    if (message == WM_INITDIALOG) {
        document = reinterpret_cast<TextDocument*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        g_textEditor = dialog;
        SetText(dialog, document->path + (document->readOnly ? L" - Read only (non-UTF-8)" : L" - HPA text editor"));
        SendMessageW(body, EM_SETLIMITTEXT, 2 * 1024 * 1024 + 1, 0);
        SetWindowTextW(body, document->text.c_str());
        document->text.clear();
        SendMessageW(body, EM_SETMODIFY, FALSE, 0);
        SendMessageW(body, EM_SETREADONLY, document->readOnly, 0);
        EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
        SetFocus(body);
        return FALSE;
    }
    if (!document) return FALSE;
    if (message == WM_DESTROY) {
        if (!WipeEditorBuffer(body))
            WriteAuditLog(L"Text editor buffer cleanup could not be verified.\r\n");
        document->text.clear();
        g_textEditor = nullptr;
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == IDC_TEXT_BODY && HIWORD(wParam) == EN_CHANGE) {
        EnableWindow(GetDlgItem(dialog, IDOK), !g_busy && g_direct && !document->readOnly);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == IDOK) {
        if (g_busy || !g_direct || g_sessionStale || g_closePending || document->readOnly) return TRUE;
        nthmem::String bytes;
        const auto edited = GetSensitiveText(body);
        if (!document->Encode(edited, bytes)) {
            MessageBoxW(dialog, L"Use valid Unicode text that fits within 1 MiB when saved as UTF-8.",
                        L"Cannot save text", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        RunStoreTask(GetParent(dialog), {L"save-text", document->path, document->crc, std::to_wstring(bytes.size())},
                     kSaveText, false, bytes);
        if (g_busy) {
            SendMessageW(body, EM_SETREADONLY, TRUE, 0);
            EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
        }
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == IDCANCEL)) {
        if (g_busy) return TRUE;
        if (SendMessageW(body, EM_GETMODIFY, 0, 0) &&
            !Confirm(dialog, L"Unsaved changes", L"Discard your edits to " + document->path + L"?")) return TRUE;
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

struct DroppedFileImport {
    std::wstring source;
    std::wstring destination;
    bool replacesFile{};
};

std::wstring VaultRowText(HWND list, int row, int column) {
    LVITEMW item{};
    item.mask = LVIF_PARAM;
    item.iItem = row;
    if (row < 0 || !ListView_GetItem(list, &item) || item.lParam <= 0 ||
        static_cast<std::size_t>(item.lParam) > g_vaultEntries.size()) return {};
    const auto& entry = g_vaultEntries[static_cast<std::size_t>(item.lParam) - 1];
    return column == 0 ? entry.path : column == 1 ? entry.type : column == 2 ? entry.size : L"";
}

bool CanRenameInline() {
    return g_direct && !g_busy && !g_closePending && !g_sessionStale && g_currentTab == 0;
}

std::wstring SelectedVaultPath() {
    const int row = ListView_GetNextItem(g_vaultList, -1, LVNI_SELECTED);
    return row < 0 ? L"" : VaultRowText(g_vaultList, row, 0);
}

std::wstring SelectedVaultDirectory() {
    const int row = ListView_GetNextItem(g_vaultList, -1, LVNI_SELECTED);
    if (row < 0) return {}; // No selection means the root.
    const auto path = VaultRowText(g_vaultList, row, 0);
    if (VaultRowText(g_vaultList, row, 1) == L"DIR") return path;
    const auto slash = path.find_last_of(L'/');
    return slash == std::wstring::npos ? L"" : path.substr(0, slash);
}

std::wstring VaultParent(const std::wstring& path) {
    const auto slash = path.find_last_of(L'/');
    return slash == std::wstring::npos ? L"" : path.substr(0, slash);
}

int FindVaultRow(const std::wstring& path) {
    for (int row = 0; row < ListView_GetItemCount(g_vaultList); ++row)
        if (VaultRowText(g_vaultList, row, 0) == path) return row;
    return -1;
}

void RenderVaultList(const std::wstring& selectedPath) {
    const int topRow = ListView_GetTopIndex(g_vaultList);
    const auto topPath = VaultRowText(g_vaultList, topRow, 0);
    RECT topBounds{};
    if (!topPath.empty()) ListView_GetItemRect(g_vaultList, topRow, &topBounds, LVIR_BOUNDS);
    SendMessageW(g_vaultList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_vaultList);
    auto appendChildren = [&](auto& self, const std::wstring& parent, int depth) -> void {
        const auto children = g_vaultChildren.find(parent);
        if (children == g_vaultChildren.end()) return;
        for (const auto index : children->second) {
            auto& entry = g_vaultEntries[index];
            auto name = entry.path.substr(entry.path.find_last_of(L'/') + 1);
            const bool folder = entry.type == L"DIR";
            const bool expanded = folder && g_expandedVaultFolders.count(entry.path) != 0;
            LVITEMW item{};
            item.mask = LVIF_TEXT | LVIF_PARAM | LVIF_INDENT | LVIF_IMAGE;
            item.iItem = ListView_GetItemCount(g_vaultList);
            item.pszText = name.data();
            item.lParam = static_cast<LPARAM>(index + 1);
            item.iIndent = depth;
            item.iImage = folder ? (expanded ? 1 : 0) : 2;
            const int row = ListView_InsertItem(g_vaultList, &item);
            ListView_SetItemText(g_vaultList, row, 1, entry.type.data());
            ListView_SetItemText(g_vaultList, row, 2, entry.size.data());
            if (expanded) self(self, entry.path, depth + 1);
        }
    };
    appendChildren(appendChildren, L"", 0);
    const int newTop = FindVaultRow(topPath);
    if (newTop >= 0 && !topPath.empty()) {
        RECT bounds{};
        ListView_GetItemRect(g_vaultList, newTop, &bounds, LVIR_BOUNDS);
        ListView_Scroll(g_vaultList, 0, bounds.top - topBounds.top);
    }
    auto visibleSelection = selectedPath;
    int selected = FindVaultRow(visibleSelection);
    while (selected < 0 && !visibleSelection.empty()) {
        visibleSelection = VaultParent(visibleSelection);
        selected = FindVaultRow(visibleSelection);
    }
    if (selected >= 0) {
        ListView_SetItemState(g_vaultList, selected, LVIS_SELECTED | LVIS_FOCUSED,
                             LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(g_vaultList, selected, FALSE);
    }
    FillBytesColumn(g_vaultList);
    SendMessageW(g_vaultList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_vaultList, nullptr, TRUE);
}

void ToggleVaultFolder(int row) {
    if (!CanRenameInline() || VaultRowText(g_vaultList, row, 1) != L"DIR") return;
    const auto path = VaultRowText(g_vaultList, row, 0);
    auto selected = SelectedVaultPath();
    CancelVaultMove();
    CancelInlineRename();
    if (g_expandedVaultFolders.erase(path)) {
        if (selected.rfind(path + L"/", 0) == 0) selected = path;
    } else {
        g_expandedVaultFolders.insert(path);
    }
    RenderVaultList(selected);
}

void RemapExpandedVaultFolders(const std::wstring& oldPath, const std::wstring& newPath) {
    std::set<std::wstring> folders;
    for (const auto& path : g_expandedVaultFolders)
        folders.insert(path == oldPath || path.rfind(oldPath + L"/", 0) == 0 ?
            newPath + path.substr(oldPath.size()) : path);
    g_expandedVaultFolders = std::move(folders);
}

bool RequireVaultSelection(std::wstring& path, bool fileOnly = false) {
    if (!CanRenameInline()) return false;
    const int row = ListView_GetNextItem(g_vaultList, -1, LVNI_SELECTED);
    path = SelectedVaultPath();
    if (!path.empty() && (!fileOnly || VaultRowText(g_vaultList, row, 1) == L"FILE")) return true;
    SetText(g_status, fileOnly ? L"Select a file in the list first" : L"Select a file or folder in the list first");
    SetFocus(g_vaultList);
    return false;
}

std::wstring NewVaultFolderPath() {
    const auto directory = SelectedVaultDirectory();
    for (std::size_t suffix = 1;; ++suffix) {
        const auto name = suffix == 1 ? L"New Folder" : L"New Folder (" + std::to_wstring(suffix) + L")";
        const auto path = directory + L"/" + name;
        bool exists = false;
        for (const auto& entry : g_vaultEntries) {
            if (_wcsicmp(entry.path.c_str(), path.c_str()) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists) return path;
    }
}

std::optional<DroppedFileImport> PrepareVaultFileImport(const std::wstring& source,
    const std::wstring& directory, std::wstring& error) {
    error.clear();
    if (!CanRenameInline()) {
        error = L"HPA files must be open and idle before importing a file.";
        return std::nullopt;
    }
    const auto slash = source.find_last_of(L"\\/");
    const auto filename = source.substr(slash == std::wstring::npos ? 0 : slash + 1);
    const DWORD attributes = GetFileAttributesW(source.c_str());
    if (filename.empty() || attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        error = L"Choose an existing file to import.";
        return std::nullopt;
    }
    DroppedFileImport plan{source, directory + L"/" + filename, false};
    for (const auto& entry : g_vaultEntries) {
        if (entry.path != plan.destination) continue;
        if (entry.type == L"DIR") {
            error = L"A folder already exists at the destination file path.";
            return std::nullopt;
        }
        plan.replacesFile = true;
    }
    return plan;
}

bool BeginInlineRename(int row) {
    g_inlineRenamePath.clear();
    if (!CanRenameInline() || !g_vaultMoveSource.empty() || row < 0 || row >= ListView_GetItemCount(g_vaultList)) return false;
    const auto path = VaultRowText(g_vaultList, row, 0);
    const auto slash = path.find_last_of(L'/');
    HWND edit = ListView_GetEditControl(g_vaultList);
    if (!edit || slash == std::wstring::npos || slash + 1 == path.size()) return false;
    g_inlineRenamePath = path;
    // Windows owns the editor, positioning, keyboard handling and lifetime.
    SetText(edit, path.substr(slash + 1));
    SendMessageW(edit, EM_SETSEL, 0, -1);
    // Request a native thin border; leave its layout and painting to Windows.
    SetWindowLongPtrW(edit, GWL_STYLE, GetWindowLongPtrW(edit, GWL_STYLE) | WS_BORDER);
    SetWindowPos(edit, nullptr, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return true;
}

std::optional<std::wstring> PrepareInlineRename(const std::wstring& original,
                                               const wchar_t* name, std::wstring& error) {
    error.clear();
    if (!name || original.empty()) return std::nullopt; // Escape/cancel.
    if (!CanRenameInline()) {
        error = L"Rename cancelled: HPA files must be open and idle.";
        return std::nullopt;
    }
    const std::wstring newName(name);
    if (newName.empty() || newName == L"." || newName == L".." ||
        newName.find_first_of(L"/\\") != std::wstring::npos ||
        std::any_of(newName.begin(), newName.end(), [](wchar_t c) { return c < L' '; }) ||
        std::all_of(newName.begin(), newName.end(), [](wchar_t c) { return std::iswspace(c) != 0; })) {
        error = L"Enter a file or folder name without path separators or control characters.";
        return std::nullopt;
    }
    const auto slash = original.find_last_of(L'/');
    if (slash == std::wstring::npos) return std::nullopt;
    const auto destination = original.substr(0, slash + 1) + newName;
    if (destination == original) return std::nullopt;
    bool sourceExists = false;
    for (const auto& entry : g_vaultEntries) {
        const auto& path = entry.path;
        if (path == destination) {
            error = L"A file or folder already exists at " + destination + L".";
            return std::nullopt;
        }
        if (path == original) sourceExists = true;
    }
    if (!sourceExists) {
        error = L"The original entry is no longer in the file list. Try again after reopening HPA files.";
        return std::nullopt;
    }
    return destination;
}

using StoreCommandRunner = decltype(&RunStore);

bool ConfirmVaultFileReplacement(HWND window, const std::wstring& path) {
    return MessageBoxW(window, (L"Replace the existing HPA file?\n\n" + path).c_str(),
        L"Replace HPA file", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
}

using ReplacementPrompt = decltype(&ConfirmVaultFileReplacement);

void SubmitVaultFileImports(HWND window, const std::vector<DroppedFileImport>& plans,
    StoreCommandRunner runStore = RunStore, ReplacementPrompt prompt = ConfirmVaultFileReplacement) {
    if (!CanRenameInline() || plans.empty()) return;
    // Finish every replacement decision before submitting the batch. Cancelling
    // any replacement cancels the whole import, with no backend command started.
    for (const auto& plan : plans)
        if (plan.replacesFile && !prompt(window, plan.destination)) return;
    std::vector<std::wstring> arguments{plans.size() == 1 ? L"put" : L"put-many"};
    for (const auto& plan : plans) {
        arguments.push_back(plan.source);
        arguments.push_back(plan.destination);
    }
    SetText(g_output, L"");
    runStore(window, arguments, plans.size() == 1 ? L"Import file to " + plans.front().destination :
        L"Import " + std::to_wstring(plans.size()) + L" files", false);
}

// Empty space targets the root. Hit-test all columns, but exclude headers,
// scrollbars, file rows and points outside the list's client area.
std::optional<std::wstring> VaultDropDirectory(POINT point, int& row, std::wstring& error) {
    RECT client{}, header{};
    GetClientRect(g_vaultList, &client);
    GetWindowRect(ListView_GetHeader(g_vaultList), &header);
    MapWindowPoints(HWND_DESKTOP, g_vaultList, reinterpret_cast<POINT*>(&header), 2);
    if (!PtInRect(&client, point) || PtInRect(&header, point)) {
        error = L"Drop onto a folder row or empty space inside the file list.";
        return std::nullopt;
    }
    LVHITTESTINFO hit{};
    hit.pt = point;
    row = ListView_SubItemHitTest(g_vaultList, &hit);
    if (row < 0) return L"";
    if (VaultRowText(g_vaultList, row, 1) != L"DIR") {
        error = L"Drop onto a folder row or empty space, rather than a file row.";
        return std::nullopt;
    }
    return VaultRowText(g_vaultList, row, 0);
}

std::optional<std::wstring> PrepareVaultMove(const std::wstring& source, POINT point,
                                           std::wstring& error) {
    error.clear();
    if (!CanRenameInline()) {
        error = L"HPA files must be open and idle before moving an entry.";
        return std::nullopt;
    }
    bool found = false, directory = false;
    for (const auto& entry : g_vaultEntries) {
        if (entry.path != source) continue;
        found = true;
        directory = entry.type == L"DIR";
        break;
    }
    const auto slash = source.find_last_of(L'/');
    if (!found || slash == std::wstring::npos || slash + 1 == source.size()) {
        error = L"The original entry is no longer in the file list.";
        return std::nullopt;
    }
    int row = -1;
    const auto target = VaultDropDirectory(point, row, error);
    if (!target) return std::nullopt;
    if (directory && (*target == source || target->rfind(source + L"/", 0) == 0)) {
        error = L"A folder cannot be moved inside itself or one of its subfolders.";
        return std::nullopt;
    }
    const auto destination = *target + L"/" + source.substr(slash + 1);
    if (destination == source) return std::nullopt;
    for (const auto& entry : g_vaultEntries) {
        if (entry.path == destination) {
            error = L"A file or folder already exists at " + destination + L".";
            return std::nullopt;
        }
    }
    return destination;
}

void UpdateVaultMove(POINT point) {
    if (g_vaultMoveSource.empty()) return;
    std::wstring error;
    const auto destination = PrepareVaultMove(g_vaultMoveSource, point, error);
    ListView_SetItemState(g_vaultList, -1, 0, LVIS_DROPHILITED);
    if (destination) {
        int row = -1;
        VaultDropDirectory(point, row, error);
        if (row >= 0) ListView_SetItemState(g_vaultList, row, LVIS_DROPHILITED, LVIS_DROPHILITED);
        SetText(g_status, L"Move to " + *destination + L" (Escape to cancel)");
    } else {
        SetText(g_status, error.empty() ? L"Already in this folder (Escape to cancel)" : error);
    }
    SetCursor(LoadCursorW(nullptr, destination ? IDC_SIZEALL : IDC_NO));
}

bool BeginVaultMove(int row) {
    CancelVaultMove();
    if (!CanRenameInline() || row < 0 || row >= ListView_GetItemCount(g_vaultList)) return false;
    CancelInlineRename();
    g_vaultMoveSource = VaultRowText(g_vaultList, row, 0);
    if (g_vaultMoveSource.empty()) return false;
    SetFocus(g_vaultList);
    SetCapture(g_vaultList);
    if (GetCapture() != g_vaultList) { CancelVaultMove(); return false; }
    SetTimer(g_vaultList, kVaultMoveTimer, 80, nullptr);
    SetText(g_status, L"Drop onto a folder to move inside it, or empty space to move to root. Escape cancels.");
    return true;
}

void ScrollVaultMove() {
    if (g_vaultMoveSource.empty()) return;
    POINT point{};
    GetCursorPos(&point);
    ScreenToClient(g_vaultList, &point);
    RECT client{}, header{};
    GetClientRect(g_vaultList, &client);
    GetWindowRect(ListView_GetHeader(g_vaultList), &header);
    MapWindowPoints(HWND_DESKTOP, g_vaultList, reinterpret_cast<POINT*>(&header), 2);
    if (PtInRect(&client, point) && point.y >= header.bottom) {
        if (point.y < header.bottom + 18) ListView_Scroll(g_vaultList, 0, -20);
        else if (point.y > client.bottom - 18) ListView_Scroll(g_vaultList, 0, 20);
    }
    UpdateVaultMove(point);
}

void CompleteVaultMove(HWND window, POINT point, StoreCommandRunner runStore = RunStore) {
    const auto source = g_vaultMoveSource;
    CancelVaultMove();
    if (source.empty()) return;
    std::wstring error;
    const auto destination = PrepareVaultMove(source, point, error);
    if (!destination) {
        SetText(g_status, error.empty() ? L"Entry is already in that folder" : error);
        if (!error.empty()) { AppendLog(L"\r\n" + error + L"\r\n"); MessageBeep(MB_ICONWARNING); }
        return;
    }
    SetText(g_output, L"");
    runStore(window, {L"rename", source, *destination}, L"Move " + source + L" to " + *destination, false);
}

void FinishVaultMove(HWND window, POINT point) { CompleteVaultMove(window, point); }

void EndInlineRename(HWND window, const wchar_t* name, StoreCommandRunner runStore = RunStore) {
    const auto original = g_inlineRenamePath;
    g_inlineRenamePath.clear();
    std::wstring error;
    const auto destination = PrepareInlineRename(original, name, error);
    if (!destination) {
        if (!error.empty()) {
            AppendLog(L"\r\n" + error + L"\r\n");
            SetText(g_status, error);
            MessageBeep(MB_ICONWARNING);
        }
        return;
    }
    SetText(g_output, L"");
    runStore(window, {L"rename", original, *destination}, L"Rename " + original + L" to " + *destination, false);
}

// Consumes the Shell drop handle on every path. Preparing a drop never writes
// to disk; the normal RunStore path retains identity/bounds checks and refresh.
std::optional<std::vector<DroppedFileImport>> PrepareVaultFileDrop(HWND list, HDROP drop,
                                                     std::wstring& error,
                                                     const std::optional<POINT>& deliveredScreenPoint = std::nullopt) {
    struct DropCleanup {
        HDROP handle;
        ~DropCleanup() { DragFinish(handle); }
    } cleanup{drop};
    error.clear();
    if (g_busy || !g_direct || g_closePending || g_sessionStale || g_currentTab != 0) {
        error = g_busy ? L"Wait for the current operation to finish before dropping a file." :
            L"Open HPA files or prepare HPA storage before dropping a file.";
        return std::nullopt;
    }
    const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
    if (count == 0) {
        error = L"Drop one or more files. Folder drops are not supported.";
        return std::nullopt;
    }
    POINT point{};
    // The Shell payload may carry an unset (0,0) or parent-relative point.
    // Real deliveries supply MSG.pt (or a cursor snapshot for sent messages),
    // captured before file validation or any modal UI. Never guess a folder by
    // trying multiple coordinate systems until one happens to hit a valid row.
    bool pointValid = false;
    if (deliveredScreenPoint) {
        point = *deliveredScreenPoint;
        pointValid = ScreenToClient(list, &point) != FALSE;
    } else {
        const bool clientCoordinates = DragQueryPoint(drop, &point) != FALSE;
        pointValid = clientCoordinates || ScreenToClient(list, &point) != FALSE;
    }
    if (!pointValid) {
        error = L"Could not locate the dropped file in the file list.";
        return std::nullopt;
    }
    RECT client{};
    GetClientRect(list, &client);
    RECT header{};
    GetWindowRect(ListView_GetHeader(list), &header);
    MapWindowPoints(HWND_DESKTOP, list, reinterpret_cast<POINT*>(&header), 2);
    if (!PtInRect(&client, point) || PtInRect(&header, point)) {
        error = L"Drop the file onto a folder row or empty space in the file list.";
        return std::nullopt;
    }
    LVHITTESTINFO hit{};
    hit.pt = point;
    const int row = ListView_SubItemHitTest(list, &hit);
    std::wstring directory;
    if (row >= 0) {
        if (VaultRowText(list, row, 1) != L"DIR") {
            error = L"Drop onto a folder row or empty space, rather than a file row.";
            return std::nullopt;
        }
        directory = VaultRowText(list, row, 0);
    }
    std::vector<DroppedFileImport> plans;
    for (UINT index = 0; index < count; ++index) {
        const UINT length = DragQueryFileW(drop, index, nullptr, 0);
        std::wstring source(static_cast<std::size_t>(length) + 1, L'\0');
        if (!length || DragQueryFileW(drop, index, source.data(), length + 1) != length) {
            error = L"Could not read a dropped file path. No files imported.";
            return std::nullopt;
        }
        source.resize(length);
        const auto plan = PrepareVaultFileImport(source, directory, error);
        if (!plan) return std::nullopt;
        for (const auto& previous : plans) {
            if (_wcsicmp(previous.destination.c_str(), plan->destination.c_str()) == 0) {
                error = L"Two dropped files have the same destination name. No files imported.";
                return std::nullopt;
            }
        }
        plans.push_back(*plan);
    }
    return plans;
}

void ImportVaultFileDrop(HWND window, HDROP drop, const std::optional<POINT>& screenPoint,
                         const wchar_t* pointSource, StoreCommandRunner runStore = RunStore) {
    POINT payloadPoint{};
    const bool payloadClient = DragQueryPoint(drop, &payloadPoint) != FALSE;
    RECT listBounds{};
    GetWindowRect(g_vaultList, &listBounds);
    std::wstring error;
    const auto plan = PrepareVaultFileDrop(g_vaultList, drop, error, screenPoint);
    std::wostringstream diagnostic;
    diagnostic << L"SHELL DROP: payload=(" << payloadPoint.x << L"," << payloadPoint.y
        << L") " << (payloadClient ? L"client" : L"screen") << L"; position source=" << pointSource;
    if (screenPoint) diagnostic << L"; screen=(" << screenPoint->x << L"," << screenPoint->y << L")";
    diagnostic << L"; list screen bounds=(" << listBounds.left << L"," << listBounds.top
        << L"," << listBounds.right << L"," << listBounds.bottom << L"); "
        << (plan ? L"files=" + std::to_wstring(plan->size()) + L"; first destination=" + plan->front().destination :
                   L"refused=" + error) << L"\r\n";
    WriteAuditLog(diagnostic.str());
    if (!plan) {
        MessageBoxW(window, error.c_str(), L"Import dropped files", MB_OK | MB_ICONINFORMATION);
        return;
    }
    SubmitVaultFileImports(window, *plan, runStore);
}

void HandleVaultFileDrop(HWND window, HDROP drop) {
    // Sent messages and nested modal pumps do not pass through our MSG loop.
    // Snapshot immediately, before file I/O or dialogs can move/delay the cursor.
    POINT screenPoint{};
    const bool available = GetCursorPos(&screenPoint) != FALSE;
    ImportVaultFileDrop(window, drop, available ? std::optional<POINT>(screenPoint) : std::nullopt,
                       available ? L"delivery cursor" : L"payload fallback");
}

void ToggleFullscreen(HWND window) {
    if (!g_fullscreen) {
        MONITORINFO monitor{sizeof(monitor)};
        if (!GetWindowPlacement(window, &g_windowedPlacement) ||
            !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return;
        g_windowedStyle = GetWindowLongPtrW(window, GWL_STYLE);
        g_fullscreen = true;
        SetWindowLongPtrW(window, GWL_STYLE, g_windowedStyle & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(window, HWND_TOP, monitor.rcMonitor.left, monitor.rcMonitor.top,
            monitor.rcMonitor.right - monitor.rcMonitor.left,
            monitor.rcMonitor.bottom - monitor.rcMonitor.top, SWP_FRAMECHANGED);
    } else {
        g_fullscreen = false;
        SetWindowLongPtrW(window, GWL_STYLE, g_windowedStyle);
        SetWindowPlacement(window, &g_windowedPlacement);
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
}

void DispatchGuiMessage(const MSG& message, StoreCommandRunner runStore = RunStore) {
    // Handle keys from focused child controls, but leave modal editor/password
    // dialogs and Escape during an inline rename or drag to their own handlers.
    if (message.message == WM_KEYDOWN && g_mainWindow && IsWindowEnabled(g_mainWindow) &&
        GetAncestor(message.hwnd, GA_ROOT) == g_mainWindow &&
        (message.wParam == VK_F11 || (message.wParam == VK_ESCAPE && g_fullscreen &&
            !ListView_GetEditControl(g_vaultList) && g_vaultMoveSource.empty()))) {
        if (!(message.lParam & (1LL << 30))) ToggleFullscreen(g_mainWindow);
        return;
    }
    if (message.message == WM_DROPFILES && message.hwnd == g_vaultList) {
        // MSG.pt is the screen position when Windows posted this event, so later
        // mouse motion does not retarget a queued drop to another folder.
        ImportVaultFileDrop(GetAncestor(message.hwnd, GA_ROOT),
            reinterpret_cast<HDROP>(message.wParam), message.pt, L"queued event", runStore);
        return;
    }
    TranslateMessage(&message);
    DispatchMessageW(&message);
}

bool EnableVaultFileDrops(HWND list) {
    // Explorer is normally unelevated, while this app requires Administrator.
    // Allow only Shell drop messages on this list, never process-wide messages.
    constexpr UINT kCopyGlobalData = 0x0049; // Shell's global-memory drop transport.
    bool filtersAllowed = true;
    for (UINT message : {static_cast<UINT>(WM_DROPFILES), static_cast<UINT>(WM_COPYDATA), kCopyGlobalData}) {
        if (!ChangeWindowMessageFilterEx(list, message, MSGFLT_ALLOW, nullptr)) filtersAllowed = false;
    }
    // Registration is still useful for same-integrity Explorer/test processes
    // when a host policy refuses one of the elevated message-filter changes.
    DragAcceptFiles(list, TRUE);
    return filtersAllowed;
}

std::wstring OfflineCommand(const std::wstring& disk) {
    return L"powershell.exe -NoProfile -Command \"$ErrorActionPreference='Stop'; "
           L"Set-Disk -Number " + disk + L" -IsOffline $true; "
           L"Write-Output 'Disk is offline and ready for protected raw access.'\"";
}


std::wstring WorkflowCommand(const std::wstring& action, const std::wstring& disk,
                             const std::wstring& size, const std::wstring& serial,
                             const std::wstring& resumeTarget, UnlockSettings unlock,
                             unsigned tripwireMinutes, const std::wstring& tripwireTarget) {
    // Process-scoped policy permits our locally built script without altering machine policy.
    std::vector<std::wstring> args{L"-NoProfile", L"-NonInteractive", L"-ExecutionPolicy", L"RemoteSigned", L"-File",
        ToolPath(L"disk_workflow.ps1"), L"-Action", action, L"-DiskNumber", disk,
        L"-AtaSerial", serial};
    if (action != L"Open" || !resumeTarget.empty()) {
        args.push_back(L"-SizeMiB");
        args.push_back(size);
    }
    if (action != L"Plan") args.push_back(L"-Confirmed");
    if (action == L"Create" || action == L"Open" || action == L"Close")
        args.push_back(L"-PasswordStdin");
    if (action == L"Close" || action == L"Destroy") args.push_back(L"-WaitForReconnect");
    if (!resumeTarget.empty()) { args.push_back(L"-ResumeTarget"); args.push_back(resumeTarget); }
    if (action == L"Create" && unlock.maxAttempts) {
        args.insert(args.end(), {L"-MaxUnlockAttempts", std::to_wstring(unlock.maxAttempts),
                                 L"-AttemptWindowMinutes", std::to_wstring(unlock.attemptWindowMinutes),
                                 L"-LockoutMinutes", std::to_wstring(unlock.lockoutMinutes)});
    }
    if (tripwireMinutes) {
        args.insert(args.end(), {L"-TripwireMinutes", std::to_wstring(tripwireMinutes),
                                 L"-TripwireTarget", tripwireTarget});
    }
    return BuildCommand(L"powershell.exe", args);
}

void RunWorkflow(HWND window, const std::wstring& action, const std::wstring& disk,
                 const std::wstring& size, const std::wstring& serial, UnlockSettings unlock = {}) {
    const bool needsPassword = action == L"Create" || action == L"Open" || action == L"Close";
    RunAsync(window, WorkflowCommand(action, disk, size, serial, {}, unlock), L"Disk workflow: " + action,
             needsPassword ? PasswordLineInput() : nthmem::String{});
}

void ResetGuided() {
    g_guided = {};
}

unsigned TripwireTriggerMinutes(const TaskResult& result) {
    if (!result.directSource || result.exitCode != 72) return 0;
    auto output = result.output.view();
    constexpr std::string_view marker = "NTH_TRIPWIRE_LOCK ";
    while (!output.empty()) {
        const auto end = output.find('\n');
        auto line = output.substr(0, end);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.substr(0, marker.size()) == marker) {
            line.remove_prefix(marker.size());
            unsigned minutes{};
            const auto parsed = std::from_chars(line.data(), line.data() + line.size(), minutes);
            if (parsed.ec == std::errc{} && parsed.ptr == line.data() + line.size() && minutes <= 10080)
                return minutes;
        }
        if (end == std::string_view::npos) break;
        output.remove_prefix(end + 1);
    }
    return 0;
}

void BeginTripwireClose(HWND window, unsigned minutes) {
    const auto message = L"Tripwire triggered. Closing the HPA and applying a " + std::to_wstring(minutes) + L"-minute lockout.";
    AppendLog(L"\r\n" + message + L"\r\n");
    WriteAuditLog(message + L"\r\n");
    g_guided = {GuidedFlow::SaveAndHide, 1, g_directDisk, g_directSerial, g_directSize};
    const auto command = WorkflowCommand(L"Close", g_directDisk, g_directSize, g_directSerial,
        {}, {}, minutes, g_sessionTarget);
    SetBusy(false, message.c_str());
    RunAsync(window, command, L"Disk workflow: Close", PasswordLineInput());
    g_closePending = true;
    SetDirectMode(false);
    ClearVaultUi();
    ClearVaultPassword();
    SetText(g_status, message.c_str());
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
        ClearVaultPassword();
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
        ClearVaultPassword();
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
        SelectWorkflowDisk(static_cast<unsigned int>(std::stoi(number)));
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
    CancelVaultMove();
    CancelInlineRename();
    const auto selectedPath = g_selectionAfterRefresh.empty() ? SelectedVaultPath() : g_selectionAfterRefresh;
    g_selectionAfterRefresh.clear();
    // Item data refers into this complete snapshot, including collapsed contents.
    // Capture the selection before replacing it; rows only show the basename.
    ListView_DeleteAllItems(g_vaultList);
    g_vaultEntries.clear();
    g_vaultChildren.clear();
    std::wistringstream lines(output);
    std::wstring line;
    std::set<std::wstring> directories;
    while (std::getline(lines, line)) {
        if (line.rfind(L"DIR", 0) != 0 && line.rfind(L"FILE", 0) != 0) continue;
        std::wistringstream fields(line);
        std::wstring type;
        std::wstring size;
        std::wstring path;
        fields >> type >> size;
        std::getline(fields >> std::ws, path);
        if (!path.empty() && path.back() == L'\r') path.pop_back();
        if ((type != L"DIR" && type != L"FILE") || path.size() < 2 || path.front() != L'/') continue;
        if (type == L"DIR") directories.insert(path);
        g_vaultChildren[VaultParent(path)].push_back(g_vaultEntries.size());
        g_vaultEntries.push_back({path, type, size});
    }
    for (auto folder = g_expandedVaultFolders.begin(); folder != g_expandedVaultFolders.end();) {
        if (!directories.count(*folder)) folder = g_expandedVaultFolders.erase(folder);
        else ++folder;
    }
    // Sum each live file into every ancestor, including collapsed folders.
    // Directory records themselves contribute no payload bytes.
    std::map<std::wstring, std::uint64_t> folderBytes;
    for (const auto& directory : directories) folderBytes[directory] = 0;
    for (const auto& entry : g_vaultEntries) {
        if (entry.type != L"FILE") continue;
        std::uint64_t bytes{};
        std::wistringstream(entry.size) >> bytes;
        for (auto parent = VaultParent(entry.path); !parent.empty(); parent = VaultParent(parent)) {
            const auto folder = folderBytes.find(parent);
            if (folder != folderBytes.end()) folder->second += bytes;
        }
    }
    for (auto& entry : g_vaultEntries)
        if (entry.type == L"DIR") entry.size = std::to_wstring(folderBytes[entry.path]);
    RenderVaultList(selectedPath);
}

void HandleCommand(HWND window, int id, StoreCommandRunner runStore = RunStore,
                   ReplacementPrompt prompt = ConfirmVaultFileReplacement,
                   ImportFilePicker pickImportFile = ChooseImportFile) {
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
    std::wstring disk, serial, size, vaultPath;
    switch (id) {
        case ID_LIST_DISKS:
            RunAsync(window, BuildCommand(ToolPath(L"nothingthere.exe"), {L"--list"}),
                L"List physical disks", {}, false, false, false, {}, true);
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
                if (g_vaultPassword.empty() && !g_legacyNoPassword && !PromptVaultPassword(window, false)) break;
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
        case ID_NEW_VAULT:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) && Confirm(window, L"Prepare HPA storage",
                L"The next screen lets you set the password, retry limit, attempt window, and lockout duration. NothingThere will then check NTFS shrinkability, shrink the supported partition if needed, take the disk offline, and create the vault in its reserved sectors. Existing HPA storage must be erased first. Continue?")) {
                UnlockSettings unlock;
                if (!PromptVaultPassword(window, true, &unlock)) break;
                g_guided = {GuidedFlow::CreateDirect, 1, disk, serial, size};
                RunWorkflow(window, L"Create", disk, size, serial, unlock);
            }
            break;
        case ID_VERIFY_VAULT:
            runStore(window, {L"verify"}, L"Verify stored files", false);
            break;
        case ID_PREVIEW_TEXT:
            if (RequireVaultSelection(vaultPath, true))
                runStore(window, {L"edit-text", vaultPath}, kOpenText, false);
            break;
        case ID_MKDIR:
            if (CanRenameInline()) {
                vaultPath = NewVaultFolderPath();
                runStore(window, {L"mkdir", vaultPath}, L"Create directory " + vaultPath, false);
            }
            break;
        case ID_IMPORT: {
            if (!CanRenameInline()) break;
            const auto directory = SelectedVaultDirectory();
            const auto selected = pickImportFile(window);
            if (!selected) break;
            std::wstring error;
            const auto plan = PrepareVaultFileImport(*selected, directory, error);
            if (plan) SubmitVaultFileImports(window, {*plan}, runStore, prompt);
            else { SetText(g_status, error); MessageBeep(MB_ICONWARNING); }
            break;
        }
        case ID_EXPORT:
            if (RequireVaultSelection(vaultPath, true)) {
                const auto selected = ChooseFile(window, true, L"Export HPA file",
                    L"All files\0*.*\0Text files (*.txt)\0*.txt\0");
                if (selected) runStore(window, {L"get", vaultPath, *selected}, L"Export " + vaultPath, false);
            }
            break;
        case ID_EXPORT_ZIP: {
            const auto selected = ChooseFile(window, true, L"Export all HPA files as private encrypted 7z",
                L"7z archives (*.7z)\0*.7z\0", L"7z");
            if (selected) {
                const std::vector<std::wstring> arguments{L"-NoProfile", L"-NonInteractive",
                    L"-ExecutionPolicy", L"RemoteSigned", L"-File", ToolPath(L"export_zip.ps1"),
                    L"-DiskNumber", g_directDisk, L"-SizeMiB", g_directSize, L"-AtaSerial", g_directSerial,
                    L"-OutputPath", *selected, L"-PasswordStdin"};
                RunAsync(window, BuildCommand(L"powershell.exe", arguments), L"Export all HPA files as private 7z",
                    PasswordLineInput(), false, false, true);
            }
            break;
        }
        case ID_RENAME: {
            if (!CanRenameInline()) break;
            const int selected = ListView_GetNextItem(g_vaultList, -1, LVNI_SELECTED);
            SetFocus(g_vaultList);
            if (selected < 0) {
                SetText(g_status, L"Select a file or folder in the list to rename");
                break;
            }
            ListView_EnsureVisible(g_vaultList, selected, FALSE);
            ListView_EditLabel(g_vaultList, selected);
            break;
        }
        case ID_DELETE:
            if (RequireVaultSelection(vaultPath) &&
                Confirm(window, L"Delete HPA entry", L"Delete " + vaultPath + L" from the HPA filesystem?"))
                runStore(window, {L"delete", vaultPath}, L"Delete " + vaultPath, false);
            break;
        case ID_OPEN_HIDDEN:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial) &&
                Confirm(window, L"Open HPA files",
                L"The drive will go offline and native ATA capacity will be exposed temporarily. Saved persistent concealment is preserved. Edits use bounded ATA sector commands directly. Continue?")) {
                if (!PromptVaultPassword(window, false)) break;
                g_guided = {GuidedFlow::OpenHidden, 1, disk, serial, L""};
                RunWorkflow(window, L"Open", disk, L"", serial);
            }
            break;
        case ID_SAVE_AND_HIDE:
            if (g_vaultPassword.empty() && !g_legacyNoPassword && !PromptVaultPassword(window, false)) break;
            if (g_reconnectPending || g_sessionStale) {
                if (!RequireDiskNumber(window, disk)) break;
                // A reconnect can change the number. The serial and size stay
                // pinned; the workflow checks the saved Windows identity too.
                g_directDisk = disk;
            }
            g_guided = {GuidedFlow::SaveAndHide, 1, g_directDisk, g_directSerial, g_directSize};
            RunWorkflow(window, L"Close", g_directDisk, g_directSize, g_directSerial);
            break;
        case ID_CREATE_TRIPWIRE: {
            if (!g_direct) { RunTripwireDemo(window); break; }
            if (!CanRenameInline()) break;
            if (g_legacyNoPassword) {
                MessageBoxW(window, L"Timed tripwires require an encrypted HPA vault.", L"Create tripwire file", MB_OK);
                break;
            }
            const auto source = pickImportFile(window);
            if (!source) break;
            std::wstring error;
            const auto plan = PrepareVaultFileImport(*source, SelectedVaultDirectory(), error);
            if (!plan || plan->replacesFile) {
                SetText(g_status, plan ? L"Choose a filename that is not already in the vault." : error);
                MessageBeep(MB_ICONWARNING);
                break;
            }
            unsigned duration{};
            const auto result = DialogBoxParamW(g_instance, MAKEINTRESOURCEW(IDD_TRIPWIRE_DURATION), window,
                TripwireDurationProcedure, reinterpret_cast<LPARAM>(&duration));
            if (result == IDOK && duration) runStore(window, {L"create-lock-tripwire", *source, plan->destination,
                std::to_wstring(duration)}, L"Create tripwire file", false);
            break;
        }
        case ID_HELP:
            MessageBoxW(window,
                L"1. Detect disks, select a drive, run Test ATA and choose a size.\n"
                L"2. Plan / shrink check reports whether NTFS can provide the required space.\n"
                L"3. Prepare HPA storage shrinks NTFS if needed and opens direct editing.\n"
                L"   Choose a new password of at least 12 printable English/ASCII characters. It cannot be recovered or reset.\n"
                L"4. Import and manage files under HPA Storage. Changes are saved immediately and the list updates automatically.\n"
                L"   Drop files onto a folder row to import inside it, or empty list space to import at the root. The whole batch must fit. Existing files require replacement confirmation.\n"
                L"5. Close & conceal HPA configures persistent concealment and tries an automatic USB port cycle if capacity is stale. If that cannot verify the drive, reconnect manually and retry. NTFS comes online only when Windows capacity verifies.\n"
                L"6. Open HPA files asks for that password and returns to editing; Destroy & reclaim erases HPA storage and extends NTFS.\n\n"
                L"Opening exposes capacity only for the current power session. Saved concealment should return on power loss; confirm this on your hardware. Keep the hpa-state JSON receipts with the app. Persistent changes can be limited to one per power cycle. No automatic crash recovery is provided.",
                L"NothingThere v0.8.4", MB_OK | MB_ICONINFORMATION);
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


HIMAGELIST CreateVaultFolderImages() {
    HIMAGELIST images = ImageList_Create(16, 16, ILC_COLOR24 | ILC_MASK, 3, 0);
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, 16, 16);
    const auto oldBitmap = SelectObject(dc, bitmap);
    const COLORREF transparent = RGB(255, 0, 255);
    HBRUSH background = CreateSolidBrush(transparent);
    HBRUSH arrow = CreateSolidBrush(GetSysColor(COLOR_WINDOWTEXT));
    HPEN pen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_WINDOWTEXT));
    const auto oldBrush = SelectObject(dc, arrow);
    const auto oldPen = SelectObject(dc, pen);
    RECT bounds{0, 0, 16, 16};
    for (int image = 0; image < 3; ++image) {
        FillRect(dc, &bounds, background);
        if (image < 2) {
            POINT collapsed[3]{{5, 3}, {5, 13}, {11, 8}};
            POINT expanded[3]{{3, 5}, {13, 5}, {8, 11}};
            Polygon(dc, image == 0 ? collapsed : expanded, 3);
        }
        SelectObject(dc, oldBitmap);
        ImageList_AddMasked(images, bitmap, transparent);
        SelectObject(dc, bitmap);
    }
    SelectObject(dc, oldPen); SelectObject(dc, oldBrush); SelectObject(dc, oldBitmap);
    DeleteObject(pen); DeleteObject(arrow); DeleteObject(background); DeleteObject(bitmap);
    DeleteDC(dc); ReleaseDC(nullptr, screen);
    return images; // The list view owns this image list.
}

LRESULT CALLBACK FlatDiskSelectorProcedure(HWND control, UINT message, WPARAM wParam,
                                           LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(control, FlatDiskSelectorProcedure, id);
        return DefSubclassProc(control, message, wParam, lParam);
    }
    if (message != WM_PAINT && message != WM_PRINT && message != WM_PRINTCLIENT)
        return DefSubclassProc(control, message, wParam, lParam);

    PAINTSTRUCT paint{};
    const bool beginPaint = message == WM_PAINT && !wParam;
    HDC dc = beginPaint ? BeginPaint(control, &paint) : reinterpret_cast<HDC>(wParam);
    if (!dc) return DefSubclassProc(control, message, wParam, lParam);
    RECT bounds{};
    GetClientRect(control, &bounds);
    const int saved = SaveDC(dc);
    // Let Windows draw the contents, excluding its two-pixel recessed edge.
    IntersectClipRect(dc, 2, 2, bounds.right - 2, bounds.bottom - 2);
    const auto result = DefSubclassProc(control, message, reinterpret_cast<WPARAM>(dc), lParam);
    RestoreDC(dc, saved);
    FrameRect(dc, &bounds, GetSysColorBrush(IsWindowEnabled(control) ? COLOR_WINDOWFRAME : COLOR_GRAYTEXT));
    InflateRect(&bounds, -1, -1);
    FrameRect(dc, &bounds, GetSysColorBrush(COLOR_3DFACE));
    if (beginPaint) EndPaint(control, &paint);
    return result;
}

void LayoutTaskInterface(HWND window) {
    if (g_pages.size() != 2 || !g_output) return;
    RECT client{};
    GetClientRect(window, &client);
    const int width = client.right;
    const int dx = width - kMinimumClientWidth;
    const int dy = client.bottom - 947;
    // Share extra height between files and console. At smaller sizes keep four
    // action rows usable (at least 36 pixels each) and leave room for the log.
    const int tabDelta = std::max(-64, dy / 2);
    const auto place = [](HWND control, int x, int y, int w, int h) {
        SetWindowPos(control, nullptr, x, y, std::max(1, w), std::max(1, h),
            SWP_NOZORDER | SWP_NOACTIVATE);
    };
    place(GetDlgItem(window, ID_HEADER), 0, 0, width, 68);
    place(GetDlgItem(window, ID_HELP), width - 166, 18, 140, 32);
    place(g_settingsGroup, 18, 78, width - 36, 110);
    place(g_sessionLabel, 36, 151, width - 91, 22);
    place(g_tabs, 18, 198, width - 36, 374 + tabDelta);
    for (HWND page : g_pages) place(page, 10, 42, width - 58, 330 + tabDelta);

    HWND vault = g_pages[0];
    constexpr int topIds[]{ID_NEW_VAULT, ID_OPEN_HIDDEN, ID_SAVE_AND_HIDE, ID_VERIFY_VAULT};
    constexpr int topX[]{25, 370, 610, 910};
    constexpr int topWidth[]{330, 225, 285, 217};
    for (int i = 0; i < 4; ++i) {
        const int leftExtra = dx * i / 4;
        place(GetDlgItem(vault, topIds[i]), topX[i] + leftExtra, 20,
            topWidth[i] + dx * (i + 1) / 4 - leftExtra, 48);
    }
    place(g_vaultList, 25, 82, 650 + dx, 238 + tabDelta);
    const int buttonHeight = 52 + std::min(0, tabDelta) / 4;
    const int rowStep = buttonHeight + 10;
    place(GetDlgItem(vault, ID_MKDIR), 695 + dx, 82, 122, buttonHeight);
    place(GetDlgItem(vault, ID_IMPORT), 827 + dx, 82, 122, buttonHeight);
    place(GetDlgItem(vault, ID_CREATE_TRIPWIRE), 959 + dx, 82, 168, buttonHeight);
    place(GetDlgItem(vault, ID_RENAME), 695 + dx, 82 + rowStep, 211, buttonHeight);
    place(GetDlgItem(vault, ID_DELETE), 916 + dx, 82 + rowStep, 211, buttonHeight);
    place(GetDlgItem(vault, ID_PREVIEW_TEXT), 695 + dx, 82 + 2 * rowStep, 432, buttonHeight);
    place(GetDlgItem(vault, ID_EXPORT), 695 + dx, 82 + 3 * rowStep, 211, buttonHeight);
    place(GetDlgItem(vault, ID_EXPORT_ZIP), 916 + dx, 82 + 3 * rowStep, 211, buttonHeight);
    place(g_capacityGroup, 25, 15, 1103 + dx, 68);
    place(g_recoveryGroup, 25, 100, 1103 + dx, 70);

    place(g_locationLabel, 24, 575 + tabDelta, width - 51, 22);
    place(g_consoleGroup, 18, 600 + tabDelta, width - 36, 298 + dy - tabDelta);
    place(GetDlgItem(window, ID_CLEAR_LOG), width - 146, 620 + tabDelta, 105, 32);
    place(g_output, 36, 654 + tabDelta, width - 76, 224 + dy - tabDelta);
    place(g_status, 22, 910 + dy, width - 56, 25);
    InvalidateRect(window, nullptr, TRUE);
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

    g_settingsGroup = AddControl(window, L"BUTTON", L"Disk && HPA Settings", BS_GROUPBOX,
               18, 78, 1180, 110);
    AddControl(window, L"STATIC", L"Disk", SS_LEFT, 36, 108, 50, 20);
    g_disk = AddControl(window, WC_COMBOBOXW, L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP,
                        90, 104, 300, 230, ID_DISK);
    SetWindowSubclass(g_disk, FlatDiskSelectorProcedure, 1, 0);
    // Use the native edit portion, like the neighbouring input fields, but
    // keep it read-only so only detected disks can be selected.
    COMBOBOXINFO diskInfo{sizeof(diskInfo)};
    if (GetComboBoxInfo(g_disk, &diskInfo)) {
        SendMessageW(diskInfo.hwndItem, EM_SETREADONLY, TRUE, 0);
        SendMessageW(diskInfo.hwndItem, EM_SETCUEBANNER, TRUE,
            reinterpret_cast<LPARAM>(L"Detect disks, then select a drive"));
    }
    SendMessageW(g_disk, CB_SETDROPPEDWIDTH, 1000, 0);
    SendMessageW(g_disk, CB_SETCUEBANNER, 0, reinterpret_cast<LPARAM>(L"Detect disks, then select a drive"));
    // Set this after the dropdown width, which resets the native field sizing.
    SendMessageW(g_disk, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), 21);
    HWND detect = AddButton(window, L"1  Detect disks", 402, 101, 130, ID_LIST_DISKS);
    HWND test = AddButton(window, L"2  Test ATA", 544, 101, 110, ID_ATA_TEST);
    AddControl(window, L"STATIC", L"ATA serial", SS_LEFT, 670, 108, 75, 20);
    g_serial = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP |
                          ES_READONLY, 750, 104, 245, 27, ID_SERIAL);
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
    AddTip(detect, L"Populates the disk dropdown. Select the drive by its model, capacity and connection type.");
    AddTip(g_disk, L"Choose a detected disk. Expand the dropdown to see its model, capacity, bus and reported serial.");
    AddTip(test, L"Sends read-only ATA IDENTIFY and native-capacity queries. A PASS fills the ATA serial field.");
    AddTip(help, L"Explains where concealed bytes live, how to open them, and what File Explorer can see. Resize the window or maximize it; F11 toggles fullscreen and Escape leaves fullscreen.");

    g_tabs = AddControl(window, WC_TABCONTROLW, L"",
        WS_TABSTOP | TCS_TABS | TCS_FIXEDWIDTH | TCS_OWNERDRAWFIXED,
        18, 198, 1180, 374, ID_TABS, WS_EX_CONTROLPARENT);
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

    RECT pageRect{10, 42, 1168, 372};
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
        WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_EDITLABELS | WS_TABSTOP,
        25, 82, 650, 238, 0);
    SetWindowSubclass(g_vaultList, FileListSizingProcedure, 1, 0);
    ListView_SetImageList(g_vaultList, CreateVaultFolderImages(), LVSIL_SMALL);
    AddTip(g_vaultList, L"Click folder arrows to expand or collapse. Double-click a name to rename. Drag onto a folder to move, or empty space to move to root. Drop files from Explorer to import.");
    ListView_SetExtendedListViewStyle(g_vaultList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    column.pszText = const_cast<wchar_t*>(L"Name");
    column.cx = 395;
    ListView_InsertColumn(g_vaultList, 0, &column);
    column.pszText = const_cast<wchar_t*>(L"Type");
    column.cx = 85;
    ListView_InsertColumn(g_vaultList, 1, &column);
    column.pszText = const_cast<wchar_t*>(L"Bytes");
    column.cx = 135;
    ListView_InsertColumn(g_vaultList, 2, &column);
    FillBytesColumn(g_vaultList);

    constexpr int firstActionRow = 82;
    constexpr int actionButtonHeight = 52;
    constexpr int actionRowStep = 62; // Four 52-pixel rows and three 10-pixel gaps fill the 238-pixel list.
    HWND createFolder = AddButton(vault, L"Create folder", 695, firstActionRow, 211, ID_MKDIR, false, actionButtonHeight);
    HWND import = AddButton(vault, L"Import file", 827, firstActionRow, 122, ID_IMPORT, false, actionButtonHeight);
    HWND tripwire = AddButton(vault, L"Create tripwire file", 959, firstActionRow, 168, ID_CREATE_TRIPWIRE, false, actionButtonHeight);
    AddTip(tripwire, L"With an encrypted HPA open, create bait that closes the vault and starts a timed app lock. Otherwise, open the image demo.");
    AddTip(createFolder, L"Creates New Folder (or a numbered name) in the selected folder or selected file's parent; no selection uses the root.");
    AddTip(import, L"Choose a file to import into the selected folder or selected file's parent; no selection uses the root. Existing files require replacement confirmation.");
    HWND rename = AddButton(vault, L"Rename", 695, firstActionRow + actionRowStep, 211, ID_RENAME, false, actionButtonHeight);
    AddTip(rename, L"Select a file or folder in the list, then rename it using the native Windows editor.");
    AddButton(vault, L"Delete", 916, firstActionRow + actionRowStep, 211, ID_DELETE, true, actionButtonHeight);
    AddButton(vault, L"View / edit selected .txt", 695, firstActionRow + 2 * actionRowStep, 432, ID_PREVIEW_TEXT, false, actionButtonHeight);
    AddButton(vault, L"Export copy", 695, firstActionRow + 3 * actionRowStep, 211, ID_EXPORT, false, actionButtonHeight);
    HWND exportZip = AddButton(vault, L"Export private 7z", 916, firstActionRow + 3 * actionRowStep, 211, ID_EXPORT_ZIP, false, actionButtonHeight);
    AddTip(exportZip, L"Exports an AES-256 protected 7z whose file list and contents both require the vault password.");

    // Disk Tools contains capacity planning and recovery controls.
    HWND advanced = g_pages[1];
    g_capacityGroup = AddControl(advanced, L"BUTTON", L"Capacity planning", BS_GROUPBOX,
               25, 15, 1103, 68);
    HWND plan = AddButton(advanced, L"Plan / shrink check", 45, 38, 260, ID_PLAN);

    g_recoveryGroup = AddControl(advanced, L"BUTTON", L"Recovery", BS_GROUPBOX,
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
        SS_LEFT, 24, 575, 1165, 22);

    g_consoleGroup = AddControl(window, L"BUTTON", L"Console", BS_GROUPBOX,
               18, 600, 1180, 298);
    HWND clear = AddButton(window, L"Clear", 1070, 620, 105, ID_CLEAR_LOG);
    g_output = AddControl(window, L"EDIT",
        L"",
        WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        36, 654, 1140, 224, ID_OUTPUT);
    AddTip(clear, L"Clears only this on-screen console. nothingthere-gui.log is preserved.");
    g_status = AddControl(window, L"STATIC",
        L"Ready", SS_LEFT,
        22, 910, 1160, 25, ID_STATUS);
    if (!EnableVaultFileDrops(g_vaultList))
        AppendLog(L"File drops could not be enabled. Use Import file instead.\r\n");
    RefreshControlAvailability();
}

void RequestAppClose(HWND window, decltype(&MessageBoxW) notify = MessageBoxW) {
    if (g_busy) {
        notify(window, L"Wait for the current operation to finish before closing.",
               L"NothingThere", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (g_direct || g_closePending || g_sessionStale || g_reconnectPending) {
        notify(window,
            L"The HPA is still open or its concealment has not been verified.\n\n"
            L"Use Close & conceal HPA and wait for it to succeed before closing the application.\n\n"
            L"If concealment fails, follow the recovery instructions and retry. The application will remain open.",
            L"Close & conceal HPA before exiting", MB_OK | MB_ICONWARNING);
        return;
    }
    CancelInlineRename();
    DestroyWindow(window);
}

LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam,
                                 LPARAM lParam) {
    switch (message) {
        case WM_CREATE:
            g_mainWindow = window;
            CreateTaskInterface(window);
            LayoutTaskInterface(window);
            return 0;
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) LayoutTaskInterface(window);
            return 0;
        case WM_GETMINMAXINFO: {
            if (g_fullscreen) return DefWindowProcW(window, message, wParam, lParam);
            RECT minimum{0, 0, kMinimumClientWidth, kMinimumClientHeight};
            AdjustWindowRectEx(&minimum, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)),
                FALSE, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE)));
            auto* limits = reinterpret_cast<MINMAXINFO*>(lParam);
            limits->ptMinTrackSize = {minimum.right - minimum.left, minimum.bottom - minimum.top};
            return 0;
        }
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
            if (LOWORD(wParam) == ID_DISK && HIWORD(wParam) == CBN_SELCHANGE) {
                if (!g_busy && !g_direct && !g_closePending && !g_sessionStale) {
                    SetText(g_serial, L"");
                    SetText(g_status, L"Disk selected — use Test ATA to check its identity");
                }
            } else if (HIWORD(wParam) == BN_CLICKED) {
                HandleCommand(window, LOWORD(wParam));
            }
            return 0;
        case WM_NOTIFY: {
            const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
            if (notification && notification->hwndFrom == g_tabs &&
                notification->code == TCN_SELCHANGE) {
                const int selectedTab = TabCtrl_GetCurSel(g_tabs);
                if (g_currentTab == 0 && selectedTab != 0) {
                    CancelVaultMove();
                    CancelInlineRename();
                    SetText(g_output, L"");
                    ListView_SetItemState(g_vaultList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                    g_selectionAfterRefresh.clear();
                }
                g_currentTab = selectedTab;
                ShowTabPage(selectedTab);
                InvalidateRect(g_tabs, nullptr, TRUE);
            } else if (notification && notification->hwndFrom == g_vaultList &&
                notification->code == LVN_BEGINDRAG) {
                const auto* drag = reinterpret_cast<const NMLISTVIEW*>(lParam);
                BeginVaultMove(drag->iItem);
            } else if (notification && notification->hwndFrom == g_vaultList &&
                notification->code == LVN_BEGINLABELEDITW) {
                const auto* edit = reinterpret_cast<const NMLVDISPINFOW*>(lParam);
                return BeginInlineRename(edit->item.iItem) ? FALSE : TRUE;
            } else if (notification && notification->hwndFrom == g_vaultList &&
                notification->code == LVN_ENDLABELEDITW) {
                const auto* edit = reinterpret_cast<const NMLVDISPINFOW*>(lParam);
                EndInlineRename(window, edit->item.pszText);
                // The backend refresh supplies the full path after success.
                return FALSE;
            } else if (notification && notification->hwndFrom == g_vaultList &&
                (notification->code == NM_CLICK || notification->code == NM_DBLCLK)) {
                const auto* click = reinterpret_cast<const NMITEMACTIVATE*>(lParam);
                const int selected = click->iItem;
                RECT arrow{};
                // Subitem hit-test flags can describe the whole first cell.
                // Only the actual image rectangle is an expansion target.
                const bool folderArrow = selected >= 0 && VaultRowText(g_vaultList, selected, 1) == L"DIR" &&
                    ListView_GetItemRect(g_vaultList, selected, &arrow, LVIR_ICON) &&
                    PtInRect(&arrow, click->ptAction);
                if (folderArrow) {
                    if (notification->code == NM_CLICK) ToggleVaultFolder(selected);
                } else if (notification->code == NM_DBLCLK && selected >= 0 && CanRenameInline()) {
                    SetFocus(g_vaultList);
                    ListView_EditLabel(g_vaultList, selected);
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
        case kResumeSession:
            SetText(g_status, L"Reopening the idle HPA session and verifying the drive before continuing...");
            return 0;
        case kTaskComplete: {
            std::unique_ptr<TaskResult> result(
                reinterpret_cast<TaskResult*>(lParam));
            if (const auto minutes = TripwireTriggerMinutes(*result); minutes && g_direct) {
                BeginTripwireClose(window, minutes);
                return 0;
            }
            TextDocument document;
            const bool openText = result->display == kOpenText;
            const bool savedText = result->display == kSaveText;
            std::wstring output;
            if (openText) {
                document.path = result->selectionAfterChange;
                if (result->exitCode == 0 && !document.Load(result->output)) {
                    result->exitCode = 1;
                    output = L"Could not read the verified editor response.\r\n";
                }
                // Forward diagnostics only. File bytes stay out of console, audit and marker parsers.
                output += Utf8ToWide(result->output.substr(0, result->output.find("\nNTH_EDIT_TEXT ")));
                result->output.clear(); // Do not retain a second plaintext copy during the modal editor.
            } else {
                output = Utf8ToWide(result->output);
            }
            if (result->parseDiskList)
                PopulateDiskChoices(result->exitCode == 0 ? output : L"");
            if (result->exitCode == 0 && g_guided.stage == 1 &&
                ((g_guided.flow == GuidedFlow::OpenHidden && result->display == L"Disk workflow: Open") ||
                 (g_guided.flow == GuidedFlow::CreateDirect && result->display == L"Disk workflow: Create"))) {
                g_sessionTarget = ReadSessionTarget(result->output);
            }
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
            if (result->parseVaultList && result->exitCode != 0 && g_vaultList) {
                ClearVaultUi();
            }
            if (!result->recoveryLog.empty()) {
                const auto recovery = Utf8ToWide(result->recoveryLog);
                AppendLog(recovery);
                WriteAuditLog(recovery);
            }
            AppendLog(FormatConsoleOutput(*result, output));
            const std::wstring conclusion = L"\r\n[exit code " +
                std::to_wstring(result->exitCode) + L"]\r\n";
            AppendLog(conclusion);
            WriteAuditLog(result->display + L"\r\n" + output + conclusion);
            SetBusy(false, result->exitCode == 0 ? L"Completed successfully" :
                                                   L"Operation failed — inspect output");
            if (result->parseDiskList && result->exitCode == 0)
                SetText(g_status, g_diskChoices.empty() ?
                    L"No disks detected — inspect the output, then try Detect disks again" :
                    g_direct ? L"Disk list updated — the open HPA session remains locked to its drive" :
                    L"Select a disk from the dropdown, then use Test ATA");
            if (result->exitCode != 0) {
                const bool unlockLocked = HasOutputLine(result->output, "NTH_UNLOCK_LOCKED");
                if (result->display == L"Disk workflow: Open" || unlockLocked ||
                    HasOutputLine(result->output, "NTH_PASSWORD_REJECTED")) ClearVaultPassword();
                const bool sessionLost = DirectSessionWasLost(*result, output);
                const bool interruptedWrite = StoreWriteNeedsReopen(*result, output);
                const bool reconnect = output.find(L"NTH_RECONNECT_REQUIRED") != std::wstring::npos;
                if (sessionLost || interruptedWrite) {
                    EndStaleDirectSession(interruptedWrite);
                } else if (g_guided.flow == GuidedFlow::SaveAndHide) {
                    // SET MAX may have succeeded even though Windows verification failed.
                    // Do not keep a direct-edit session open against concealed sectors.
                    g_closePending = true;
                    g_reconnectPending = reconnect || output.find(L"persistent SET MAX per power cycle") != std::wstring::npos;
                    SetDirectMode(false);
                    ClearVaultUi();
                    SetText(g_sessionLabel, reconnect ? L"Persistent setting accepted - reconnect drive power, detect and select the disk, then retry Close & conceal HPA" :
                        L"Close incomplete - retry Close & conceal HPA, or Open HPA files to inspect");
                    SetText(g_locationLabel, reconnect ? L"RECONNECT REQUIRED - persistent command accepted; Windows capacity not yet verified. Disk offline." :
                        L"CONCEALMENT NOT VERIFIED - disk left offline where identity was verified. See results below.");
                    SetText(g_status, reconnect ? L"Reconnect the drive, detect and select it, then retry Close & conceal HPA" :
                        L"Close incomplete - inspect the output before proceeding");
                } else if (g_guided.flow == GuidedFlow::DestroyAndExtend &&
                    output.find(L"NTH_RECLAIM_PENDING") != std::wstring::npos) {
                    SetText(g_sessionLabel,L"Reclamation paused - Destroy & reclaim resumes with read-only checks, without another erase");
                    SetText(g_locationLabel,L"RECLAMATION PENDING - the operation is no longer waiting. Reconnect if instructed, then resume Destroy & reclaim.");
                    SetText(g_status,L"Reclamation paused - inspect the output; a retry resumes verification and extension");
                }
                ResetGuided();
                if (savedText && g_textEditor) {
                    SendDlgItemMessageW(g_textEditor, IDC_TEXT_BODY, EM_SETREADONLY, !g_direct, 0);
                    EnableWindow(GetDlgItem(g_textEditor, IDOK), g_direct);
                }
                MessageBoxW(savedText && g_textEditor ? g_textEditor : window, interruptedWrite ? L"A storage write was interrupted and may already have committed.\n\nUse Open HPA files to reload and verify the stored result before retrying. The disk may still be exposed. Do not recreate HPA storage." :
                    sessionLost ? L"The direct editing session is no longer valid. The source operation was not started.\n\nIf the drive reconnected, use Detect disks and select it from the dropdown, then select Open HPA files and retry. Do not recreate HPA storage." :
                    reconnect ? L"The persistent capacity setting was accepted, but the adapter still reports the old size. The disk was left offline.\n\nDisconnect the drive from power, reconnect it, use Detect disks and select it from the dropdown, and retry the same operation. Do not recreate HPA storage." :
                    savedText ? (L"Save failed. Your draft is still open.\n\n" + output).c_str() :
                    HasOutputLine(result->output, "NTH_TRIPWIRE_LOCKED") ? L"Tripwire cooldown is active. See the console for the unlock time." :
                    unlockLocked ? L"Too many failed attempts. See the console for the unlock time." :
                    L"The operation did not complete successfully. Inspect the output panel before continuing.",
                            L"NothingThere", MB_OK | MB_ICONWARNING);
            } else if (openText) {
                const auto closed = DialogBoxParamW(g_instance, MAKEINTRESOURCEW(IDD_TEXT_EDITOR), window,
                                                    TextEditorProcedure, reinterpret_cast<LPARAM>(&document));
                g_textEditor = nullptr;
                if (closed == -1) MessageBoxW(window, L"Could not open the text editor.", L"NothingThere", MB_OK | MB_ICONERROR);
            } else if (g_guided.flow != GuidedFlow::None) {
                ContinueGuided(window);
            } else if (result->refreshVault) {
                if (savedText && g_textEditor) EndDialog(g_textEditor, IDOK);
                if (!result->renamedFrom.empty())
                    RemapExpandedVaultFolders(result->renamedFrom, result->selectionAfterChange);
                g_selectionAfterRefresh = result->selectionAfterChange;
                // Keep refresh inside the serial task chain: no timer, polling or
                // overlapping disk access, and never refresh after a failed change.
                RunStore(window, {L"list"}, L"Update HPA file list", true);
            }
            return 0;
        }
        case WM_CLOSE:
            RequestAppClose(window);
            return 0;
        case WM_DESTROY:
            g_mainWindow = nullptr;
            g_fullscreen = false;
            CancelInlineRename();
            ClearVaultPassword();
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
        L"NothingThere v0.8.4",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1235, 985, nullptr, nullptr, instance, nullptr);
    if (!window) return 2;
    // Keep the initial window within the current monitor's usable desktop.
    MONITORINFO monitor{sizeof(monitor)};
    RECT bounds{};
    if (GetWindowRect(window, &bounds) &&
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const int width = std::min(bounds.right - bounds.left, monitor.rcWork.right - monitor.rcWork.left);
        const int height = std::min(bounds.bottom - bounds.top, monitor.rcWork.bottom - monitor.rcWork.top);
        SetWindowPos(window, nullptr,
            std::max(monitor.rcWork.left, std::min(bounds.left, monitor.rcWork.right - width)),
            std::max(monitor.rcWork.top, std::min(bounds.top, monitor.rcWork.bottom - height)),
            width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    ShowWindow(window, showCommand);
    UpdateWindow(window);

    if (!IsAdministrator()) {
        MessageBoxW(window,
            L"Direct disk operations require Administrator access. Restart the application using Run as administrator.",
            L"Administrator access required for hardware", MB_OK | MB_ICONWARNING);
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        DispatchGuiMessage(message);
    }
    return static_cast<int>(message.wParam);
}
