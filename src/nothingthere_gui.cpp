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
#include <cwchar>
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
    TripwireErase,
};

struct GuidedState {
    GuidedFlow flow{GuidedFlow::None};
    int stage{};
    std::wstring disk;
    std::wstring serial;
    std::wstring size;
    std::wstring destroyTarget;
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
bool g_tripwireErasePending{};
bool g_tripwireEraseVerified{};
std::wstring g_tripwireEraseTarget;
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
    // Read the three-line records emitted by nothingthere-ata.exe --list. Only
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
            return !g_direct && !g_closePending && !g_tripwireErasePending;
        case ID_CREATE_TRIPWIRE:
            return g_direct && !g_legacyNoPassword && !g_closePending && !g_sessionStale && !g_tripwireErasePending;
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
        g_tripwireErasePending = g_tripwireEraseVerified = false;
        g_tripwireEraseTarget.clear();
        g_sessionStale = false;
        g_closePending = false;
        g_reconnectPending = false;
        g_directDisk = g_guided.disk;
        g_directSize = g_guided.size;
        g_directSerial = g_guided.serial;
        ClearVaultUi();
        SetText(g_sessionLabel, L"Vault open — Disk " + g_directDisk);
    } else {
        g_sessionTarget.clear();
        CancelVaultMove();
        CancelInlineRename();
        SetText(g_sessionLabel, L"No vault open");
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
                             const std::wstring& tripwireTarget = {}, const std::wstring& destroyTarget = {},
                             bool passwordStdin = true);

std::wstring TaskTitle(const std::wstring& display);

void RunAsync(HWND window, const std::wstring& command,
              const std::wstring& display, std::string_view input = {},
              bool parseVaultList = false, bool refreshVault = false, bool directSource = false,
              const std::wstring& selectionAfterChange = {}, bool parseDiskList = false,
              const std::wstring& renamedFrom = {}) {
    if (g_busy) return;
    AppendLog(L"\r\n> " + TaskTitle(display) + L"\r\n");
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
    SetBusy(true, (TaskTitle(display) + L"...").c_str());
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

std::wstring ReadOpenVaultSize(const std::wstring& output) {
    std::wistringstream lines(output);
    std::wstring line, size;
    const std::wstring prefix = L"NTH_VAULT_SIZE_MIB ";
    while (std::getline(lines, line)) {
        if (line.rfind(prefix, 0) != 0) continue;
        if (!size.empty()) return {};
        auto value = line.substr(prefix.size());
        if (!value.empty() && value.back() == L'\r') value.pop_back();
        if (!IsUnsignedNumber(value) || value.size() > 6) return {};
        const auto parsed = std::stoul(value);
        if (parsed < 1 || parsed > 131071) return {};
        size = std::to_wstring(parsed);
    }
    return size;
}

bool CaptureOpenVaultSize(const TaskResult& result, const std::wstring& output) {
    // Only the successful Open workflow may supply session bounds. In particular,
    // text file previews and list output must never change the active target.
    if (result.exitCode != 0 || result.display != L"Disk workflow: Open" ||
        g_guided.flow != GuidedFlow::OpenHidden || g_guided.stage != 1) return false;
    const auto size = ReadOpenVaultSize(output);
    if (size.empty()) return false;
    g_guided.size = size;
    SetText(g_size, size);
    return true;
}

bool CaptureFailedOpenRecovery(const TaskResult& result, const std::wstring& output) {
    if (result.exitCode == 0 || result.display != L"Disk workflow: Open" ||
        g_guided.flow != GuidedFlow::OpenHidden || g_guided.stage != 1) return false;
    const bool required = HasOutputLine(result.output, "NTH_OPEN_RECOVERY_REQUIRED");
    if (!required && !HasOutputLine(result.output, "NTH_OPEN_RESTORED")) return false;
    if (required) {
        const auto size = ReadOpenVaultSize(output);
        if (size.empty()) return false;
        g_directDisk = g_guided.disk;
        g_directSerial = g_guided.serial;
        g_directSize = size;
        SetText(g_size, size);
    }
    g_closePending = required;
    g_sessionStale = g_reconnectPending = false;
    SetDirectMode(false);
    ClearVaultUi();
    SetText(g_sessionLabel, required ? L"Open incomplete — concealment needs recovery" : L"No vault open — HPA boundary restored");
    SetText(g_locationLabel, required ? L"Drive offline — concealment not verified" :
        HasOutputLine(result.output, "NTH_OPEN_RESTORED_ONLINE") ? L"HPA concealed — normal volume online" : L"HPA concealed — drive remains offline");
    SetText(g_status, required ? L"Retry Close & hide vault" : L"No vault was opened. See Console.");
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

bool CaptureDestroyPlan(const TaskResult& result, const std::wstring& output) {
    if (result.exitCode != 0 || result.display != L"Disk workflow: DetectDestroy" ||
        g_guided.flow != GuidedFlow::DestroyAndExtend || g_guided.stage != 0) return false;
    std::wistringstream lines(output);
    std::wstring line, size, target;
    const std::wstring sizePrefix = L"NTH_DESTROY_SIZE_MIB ", targetPrefix = L"NTH_DESTROY_TARGET ";
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.rfind(sizePrefix, 0) == 0) {
            if (!size.empty()) return false;
            const auto value = line.substr(sizePrefix.size());
            if (!IsUnsignedNumber(value) || value.size() > 6) return false;
            const auto parsed = std::stoul(value);
            if (parsed < 1 || parsed > 131071) return false;
            size = std::to_wstring(parsed);
        } else if (line.rfind(targetPrefix, 0) == 0) {
            if (!target.empty()) return false;
            target = line.substr(targetPrefix.size());
            if (target.size() != 64 || target.find_first_not_of(L"0123456789ABCDEF") != std::wstring::npos) return false;
        }
    }
    if (size.empty() || target.empty()) return false;
    g_guided.size = size;
    g_guided.destroyTarget = target;
    // A detection result is not an authenticated editing session. Do not retarget
    // its pinned size just because the creation field can display the reservation.
    if (!g_direct && !g_closePending && !g_sessionStale) SetText(g_size, size);
    return true;
}

bool CapturePendingTripwire(const TaskResult& result, const std::wstring& output) {
    if (result.exitCode == 0 || result.display != L"Disk workflow: Open" ||
        !HasOutputLine(result.output, "NTH_TRIPWIRE_ERASE_PENDING")) return false;
    const auto target = ReadSessionTarget(result.output);
    if (target.empty()) return false;
    auto bounds = result;
    bounds.exitCode = 0; // Reuse the strict size parser, without opening an editing session.
    if (!CaptureOpenVaultSize(bounds, output)) return false;
    g_directDisk = g_guided.disk; g_directSerial = g_guided.serial; g_directSize = g_guided.size;
    g_tripwireErasePending = g_closePending = true;
    g_tripwireEraseVerified = HasOutputLine(result.output, "NTH_TRIPWIRE_ERASED");
    g_tripwireEraseTarget = target;
    SetDirectMode(false);
    ClearVaultUi();
    ClearVaultPassword();
    return true;
}

std::wstring TaskTitle(const std::wstring& display) {
    if (display == L"Disk workflow: Open") return L"Open vault";
    if (display == L"Disk workflow: Create") return L"Create vault";
    if (display == L"Disk workflow: Close") return L"Close & hide vault";
    if (display == L"Disk workflow: DetectDestroy") return L"Detect HPA size";
    if (display == L"Disk workflow: Destroy") return L"Erase vault & reclaim space";
    if (display == L"Disk workflow: TripwireErase") return L"Processing vault";
    if (display == L"Disk workflow: Plan") return L"Check available space";
    if (display == L"Disk workflow: Online") return L"Bring drive online";
    if (display == L"List HPA files" || display == L"Update HPA file list") return L"Refresh file list";
    return display.empty() ? L"Operation" : display;
}

std::wstring FailureSummary(const TaskResult& result) {
    if (HasOutputLine(result.output, "NTH_PASSWORD_REJECTED"))
        return L"Could not unlock the vault. Check the password; vault data may also be damaged. See Console for details.";
    return TaskTitle(result.display) + L" failed. See Console for details.";
}

bool TripwireErasureVerified(const TaskResult& result) {
    return result.display == L"Disk workflow: TripwireErase" && HasOutputLine(result.output, "NTH_TRIPWIRE_ERASED");
}

std::wstring FormatConsoleOutput(const TaskResult& result, const std::wstring& output, bool recovery = false) {
    if (!recovery && result.display == L"Disk workflow: TripwireErase") {
        if (TripwireErasureVerified(result)) {
            return result.exitCode == 0 ? L"Vault contents erased and verified.\r\n" :
                L"Vault contents erased and verified. Concealment is incomplete; retry Close & hide vault.\r\n";
        }
        return L"Vault operation incomplete. File access is blocked. See nothingthere-gui.log for details.\r\n";
    }
    const bool listSummary = result.parseVaultList && result.exitCode == 0 && !recovery;
    const bool workflow = recovery || result.display.rfind(L"Disk workflow:", 0) == 0;
    const bool directFailure = result.directSource && result.exitCode != 0;
    const bool structured = workflow || directFailure || listSummary || result.display == L"Verify stored files" ||
        result.display == L"Export all HPA files as private 7z";
    if (!structured) return output;
    // Presentation only: parsers and the audit log retain the original output.
    // Do not apply these rules to successful file previews or arbitrary file text.
    std::wstring formatted = listSummary ? L"File list updated.\r\n" : L"";
    std::wstring previousLine;
    bool recoveredCapacityDetails = false;
    std::size_t begin = 0;
    const std::wstring sizePrefix = L"NTH_VAULT_SIZE_MIB ";
    while (begin < output.size()) {
        const auto end = output.find(L'\n', begin);
        auto line = output.substr(begin, end == std::wstring::npos ? end : end - begin);
        const bool carriageReturn = !line.empty() && line.back() == L'\r';
        if (carriageReturn) line.pop_back();
        const auto next = end == std::wstring::npos ? output.size() : end + 1;
        if (listSummary) {
            if (line.rfind(L"FILE ", 0) == 0 || line.rfind(L"DIR ", 0) == 0 || line.rfind(L"TYPE ", 0) == 0) {
                begin = next; continue;
            }
            if (line.rfind(L"Storage space:", 0) == 0) {
                const auto bytes = line.rfind(L'(');
                const auto unit = bytes == std::wstring::npos ? std::wstring::npos : line.find(L" bytes)", bytes);
                if (unit != std::wstring::npos && IsUnsignedNumber(line.substr(bytes + 1, unit - bytes - 1)))
                    line = L"Free space: " + line.substr(bytes + 1, unit - bytes - 1) + L" bytes.";
            } else if (line.rfind(L"Metadata reserve:", 0) == 0) {
                line = L"Imports and replacements also need temporary free space.";
            }
        }
        bool workflowStage = false;
        if (workflow) {
            for (const auto* prefix : {L"[Open] ", L"[Close] ", L"[Create] ", L"[Prepare] ", L"[Plan] ",
                    L"[Destroy] ", L"[Online] ", L"[TripwireErase] ", L"[DetectDestroy] "}) {
                if (line.rfind(prefix, 0) == 0) { line.erase(0, std::wcslen(prefix)); workflowStage = true; break; }
            }
            const auto backend = line.find(L"Backend failed (");
            if (backend != std::wstring::npos) {
                const auto reason = line.find(L"): ", backend);
                if (reason != std::wstring::npos) line.erase(backend, reason + 3 - backend);
            }
        }
        if (workflow && result.exitCode == 0 && line.rfind(L"Capacity refresh requires adapter re-enumeration:", 0) == 0) {
            recoveredCapacityDetails = true;
            line = L"Refreshing drive capacity...";
        } else if (recoveredCapacityDetails) {
            if (workflowStage || line.rfind(L"NTH_", 0) == 0 ||
                line.rfind(L"Attempting one automatic USB", 0) == 0 || line.rfind(L"Refreshing the USB connection.", 0) == 0)
                recoveredCapacityDetails = false;
            else {
                const bool capacityDetail = line.empty() || line.rfind(L"ATA IDENTIFY transport:", 0) == 0 ||
                    line.rfind(L"HPA query transport:", 0) == 0 || line.rfind(L"48-bit native-max result failed validation;", 0) == 0 ||
                    line.rfind(L"CAPACITY REFRESH (", 0) == 0 || line.rfind(L"  ATA visible bytes:", 0) == 0 ||
                    line.rfind(L"  Windows disk bytes:", 0) == 0 || line.rfind(L"  USB/SCSI reported bytes:", 0) == 0 ||
                    line.rfind(L"CAPACITY VERIFICATION FAILED:", 0) == 0;
                if (capacityDetail) { begin = next; continue; }
                recoveredCapacityDetails = false; // Preserve unexpected warnings and failures.
            }
        }
        if (workflow && line.rfind(L"Type exactly '", 0) == 0) {
            const auto prompt = line.find(L" to continue:");
            if (prompt != std::wstring::npos) {
                line.erase(0, prompt + 13);
                if (!line.empty() && line.front() == L' ') line.erase(0, 1);
            }
        }
        const bool diagnostic = line.rfind(L"ATA IDENTIFY transport:", 0) == 0 ||
            line.rfind(L"HPA query transport:", 0) == 0 ||
            line.rfind(L"48-bit native-max result failed validation;", 0) == 0;
        const bool capacityCounters = workflow && result.exitCode == 0 &&
            (line.rfind(L"  current sectors:", 0) == 0 || line.rfind(L"  native sectors:", 0) == 0 ||
             line.rfind(L"  requested sectors after command:", 0) == 0 || line.rfind(L"  sectors:", 0) == 0 ||
             line.rfind(L"  ATA visible bytes:", 0) == 0 || line.rfind(L"  Windows disk bytes:", 0) == 0 ||
             line.rfind(L"  USB/SCSI reported bytes:", 0) == 0);
        const bool control = workflow && (line.rfind(L"NTH_SESSION_TARGET ", 0) == 0 ||
            line.rfind(L"NTH_DESTROY_TARGET ", 0) == 0 || line.rfind(L"NTH_DESTROY_SIZE_MIB ", 0) == 0 ||
            line == L"NTH_USB_CYCLE_REQUESTED" || line == L"NTH_WAIT_RECONNECT");
        if (diagnostic || capacityCounters || control || line.empty()) { begin = next; continue; }
        if (workflow && line == L"NTH_VAULT_DESTROYED") line = L"Vault erased";
        else if (workflow && line.rfind(sizePrefix, 0) == 0)
            line = L"HPA size: " + line.substr(sizePrefix.size()) + L" MiB";
        else if (workflow && line.rfind(L"NTH_DISK_NUMBER ", 0) == 0)
            line = L"Reconnected drive: Disk " + line.substr(16);
        else if (workflow && line == L"NTH_RECLAIM_PENDING") line = L"Reclamation pending.";
        else if (workflow && line == L"NTH_RECONNECT_REQUIRED") line = L"Reconnect drive power before retrying.";
        else if (workflow && line == L"NTH_PERSISTENT_CONFIGURED") line = L"Concealment saved.";
        else if (line == L"NTH_UNLOCK_LOCKED") line = L"Unlock temporarily locked.";
        else if (line == L"NTH_PASSWORD_REJECTED") { begin = next; continue; }
        else if (workflow && line == L"NTH_TRIPWIRE_ERASE_PENDING")
            line = HasOutputLine(result.output, "NTH_TRIPWIRE_ERASED") ? L"Vault contents erased. Close is pending." :
                L"Vault marked for erasure. File access is blocked.";
        else if (workflow && line == L"NTH_TRIPWIRE_ERASED") { begin = next; continue; }
        else if (line.rfind(L"VERIFY PASS", 0) == 0) line = L"Vault verified.";
        else if (line.rfind(L"ZERO VERIFY PASS -", 0) == 0) line = L"Erasure verified.";
        else if (line.rfind(L"DESTRUCTION VERDICT: PASS -", 0) == 0) line = L"Vault erased and verified.";
        else if (workflow && line.rfind(L"VERDICT: PASS - ATA IDENTIFY verified ", 0) == 0) line = L"Drive capacity verified.";
        else if (line.rfind(L"PRIVATE 7Z EXPORT PASS - ", 0) == 0) line = L"Archive exported: " + line.substr(25);
        else if (line.rfind(L"Protection: encrypted 7z header", 0) == 0) line = L"Password required to view names and files.";
        else if (workflow && line == L"PASS") { begin = next; continue; }
        else if (workflow && line.rfind(L"HPA CAPACITY CHANGE (", 0) == 0) line = L"Updating drive capacity...";
        else if (workflow && line.rfind(L"CAPACITY REFRESH (", 0) == 0) line = L"Checking drive capacity...";
        else if (workflow && line.rfind(L"CAPACITY REFRESH PASS -", 0) == 0) line = L"Drive capacity verified.";
        else if (workflow && line == L"Created NothingThere filesystem image: physical HPA storage") line = L"Vault created.";
        else if (directFailure && line == L"NTH_DIRECT_SESSION_INVALID")
            line = L"Editing session ended. Use Open vault to continue.";
        else if (directFailure && line == L"NTH_STORE_REOPEN_REQUIRED")
            line = L"Write interrupted. Reopen the vault and check whether your changes were saved before retrying.";
        if (line == previousLine && (line == L"Drive capacity verified." || line == L"Vault verified.")) {
            begin = next;
            continue;
        }
        previousLine = line;
        formatted += line;
        if (carriageReturn) formatted += L'\r';
        if (end == std::wstring::npos) break;
        formatted += L'\n';
        begin = next;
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
    SetText(g_sessionLabel, L"Vault closed — reopen required");
    SetText(g_locationLabel, interruptedWrite ? L"Write interrupted — the disk may still be exposed" :
            L"Editing session no longer verified");
    SetText(g_status, interruptedWrite ? L"Reopen the vault and check whether your changes were saved before retrying" :
            L"Detect and select the reconnected disk, then use Open vault");
}

bool RequireDiskNumber(HWND window, std::wstring& disk) {
    disk = SelectedDiskNumber();
    if (!disk.empty()) return true;
    MessageBoxW(window,
        L"Use Detect disks, then select a drive. Check its model and size before continuing.",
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
    decltype(&MessageBoxW) notify{MessageBoxW};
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
        auto password = GetSensitiveText(GetDlgItem(dialog, IDC_VAULT_PASSWORD));
        auto confirmation = GetSensitiveText(GetDlgItem(dialog, IDC_VAULT_PASSWORD_CONFIRM));
        if (state->creating && password.view() != confirmation.view()) {
            state->notify(dialog, L"The passwords do not match.",
                L"Password mismatch", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        if (!state->creating && password.empty()) {
            state->legacyNoPassword = true;
            state->unlock = {};
            state->password.clear();
            SetWindowTextW(GetDlgItem(dialog, IDC_VAULT_PASSWORD), L"");
            SetWindowTextW(GetDlgItem(dialog, IDC_VAULT_PASSWORD_CONFIRM), L"");
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (state->creating && GetWindowTextLengthW(GetDlgItem(dialog, IDC_VAULT_MAX_ATTEMPTS))) {
            BOOL attemptsValid{}, windowValid{}, minutesValid{};
            const UINT attempts = GetDlgItemInt(dialog, IDC_VAULT_MAX_ATTEMPTS, &attemptsValid, FALSE);
            const UINT window = GetDlgItemInt(dialog, IDC_VAULT_ATTEMPT_WINDOW, &windowValid, FALSE);
            const UINT minutes = GetDlgItemInt(dialog, IDC_VAULT_LOCKOUT_MINUTES, &minutesValid, FALSE);
            if (!attemptsValid || attempts < 1 || attempts > 999 ||
                !windowValid || window < 1 || window > 10080 ||
                !minutesValid || minutes < 1 || minutes > 10080) {
                state->notify(dialog, L"Enter 1–999 failed attempts. Set both the attempt window and lockout duration to 1–10,080 minutes. Leave failed attempts blank for unlimited retries.",
                    L"Check retry settings", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            state->unlock = {attempts, window, minutes};
        } else {
            state->unlock = {};
        }
        if (password.size() < 12) {
            state->notify(dialog, L"Enter a password of at least 12 characters.",
                L"Password too short", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        if (std::any_of(password.begin(), password.end(), [](wchar_t character) {
                return character < L' ' || character > L'~';
            })) {
            state->notify(dialog, L"Use printable ASCII characters only.",
                L"Unsupported password character", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        auto utf8 = Utf8Secret(password.view());
        if (utf8.size() < 12 || utf8.size() > 1024) {
            if (!utf8.empty()) SecureZeroMemory(utf8.data(), utf8.size());
            state->notify(dialog, L"The password could not be encoded securely.",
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

bool ConfirmDestructiveTripwire(HWND window, decltype(&MessageBoxW) notify = MessageBoxW) {
    return notify(window,
        L"Previewing/editing the bait, exporting a copy of it, or exporting the whole vault as private 7z "
        L"permanently erases ALL contents of this vault. There is no further confirmation when triggered.\n\n"
        L"Erasure is verified and the HPA reservation stays in place. Power loss can interrupt erasure. "
        L"Listing, renaming and verification do not trigger erasure.",
        L"Create destructive tripwire", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

void RunHardware(HWND window, const std::vector<std::wstring>& arguments,
                 const std::wstring& display, std::string_view input = {}) {
    const auto executable = ToolPath(L"bin\\nothingthere-ata.exe");
    RunAsync(window, BuildCommand(executable, arguments), display, input);
}

void RunStoreTask(HWND window, const std::vector<std::wstring>& arguments,
                  const std::wstring& display, bool parseVaultList, std::string_view input) {
    if (!g_direct || arguments.empty()) {
        MessageBoxW(window, L"Create or open a vault first.",
                L"No vault open", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (g_vaultPassword.empty() && !g_legacyNoPassword) {
        MessageBoxW(window, L"The HPA session is locked. Open vault and enter its password. Leave blank only for an existing unencrypted vault.",
                    L"Password required", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::vector<std::wstring> actual{g_legacyNoPassword ? L"--legacy-no-password" : L"--password-stdin",
                                    L"--disk", g_directDisk, L"--size-mib", g_directSize,
                                    L"--serial", g_directSerial};
    actual.insert(actual.end(), arguments.begin(), arguments.end());
    const auto& operation = arguments.front();
    const bool changesContents = operation == L"mkdir" || operation == L"put" || operation == L"put-many" ||
        operation == L"rename" || operation == L"delete" || operation == L"save-text" || operation == L"create-erase-tripwire";
    const bool editorOperation = operation == L"edit-text" || operation == L"save-text";
    const nthmem::String framed = g_legacyNoPassword ? nthmem::String(input) : PasswordFramedInput(input);
    RunAsync(window, BuildCommand(ToolPath(L"bin\\nothingthere-store.exe"), actual),
             display, framed, parseVaultList, changesContents, true,
             (editorOperation || operation == L"create-erase-tripwire") ? arguments.at(1) :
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
    SetText(g_status, fileOnly ? L"Select a file first" : L"Select a file or folder first");
    SetFocus(g_vaultList);
    return false;
}

std::wstring NewVaultEntryPath(const std::wstring& stem, const std::wstring& extension = {}) {
    const auto directory = SelectedVaultDirectory();
    for (std::size_t suffix = 1;; ++suffix) {
        const auto name = stem + (suffix == 1 ? L"" : L" (" + std::to_wstring(suffix) + L")") + extension;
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

std::wstring NewVaultFolderPath() { return NewVaultEntryPath(L"New Folder"); }
std::wstring NewVaultTripwirePath() { return NewVaultEntryPath(L"Tripwire", L".txt"); }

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
            L"Create or open a vault first.";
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
                             const std::wstring& tripwireTarget, const std::wstring& destroyTarget,
                             bool passwordStdin) {
    // Process-scoped policy permits our locally built script without altering machine policy.
    std::vector<std::wstring> args{L"-NoProfile", L"-NonInteractive", L"-ExecutionPolicy", L"RemoteSigned", L"-File",
        ToolPath(L"disk_workflow.ps1"), L"-Action", action, L"-DiskNumber", disk,
        L"-AtaSerial", serial};
    if ((action != L"Open" && action != L"DetectDestroy") || !resumeTarget.empty()) {
        args.push_back(L"-SizeMiB");
        args.push_back(size);
    }
    if (action != L"Plan" && action != L"DetectDestroy") args.push_back(L"-Confirmed");
    if (passwordStdin && (action == L"Create" || action == L"Open" || action == L"Close" || action == L"TripwireErase"))
        args.push_back(L"-PasswordStdin");
    if (action == L"Close" || action == L"Destroy" || action == L"TripwireErase") args.push_back(L"-WaitForReconnect");
    if (!resumeTarget.empty()) { args.push_back(L"-ResumeTarget"); args.push_back(resumeTarget); }
    if (action == L"Create" && unlock.maxAttempts) {
        args.insert(args.end(), {L"-MaxUnlockAttempts", std::to_wstring(unlock.maxAttempts),
                                 L"-AttemptWindowMinutes", std::to_wstring(unlock.attemptWindowMinutes),
                                 L"-LockoutMinutes", std::to_wstring(unlock.lockoutMinutes)});
    }
    if (!tripwireTarget.empty()) {
        args.insert(args.end(), {L"-TripwireTarget", tripwireTarget});
    }
    if (!destroyTarget.empty()) args.insert(args.end(), {L"-DestroyTarget", destroyTarget});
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

bool TripwireTriggered(const TaskResult& result) {
    return result.directSource && result.exitCode == 72 &&
        HasOutputLine(result.output, "NTH_TRIPWIRE_ERASE");
}

bool CloseNeedsPassword() {
    return !g_tripwireEraseVerified && g_vaultPassword.empty() && !g_legacyNoPassword;
}

void BeginTripwireErase(HWND window) {
    const std::wstring message = L"Processing vault...";
    if (!g_tripwireErasePending) {
        WriteAuditLog(L"Tripwire triggered. Starting verified erasure.\r\n");
        g_tripwireEraseTarget = g_sessionTarget;
    }
    g_tripwireErasePending = true;
    g_guided = {GuidedFlow::TripwireErase, 1, g_directDisk, g_directSerial, g_directSize};
    const auto input = g_tripwireEraseVerified ? nthmem::String{} : PasswordLineInput();
    const auto command = WorkflowCommand(L"TripwireErase", g_directDisk, g_directSize, g_directSerial,
        {}, {}, g_tripwireEraseTarget, {}, !input.empty());
    SetBusy(false, message.c_str());
    RunAsync(window, command, L"Disk workflow: TripwireErase", input);
    g_closePending = true;
    SetDirectMode(false);
    ClearVaultUi();
    ClearVaultPassword();
    SetText(g_status, message.c_str());
}

void RunDetectedDestroy(HWND window) {
    RunAsync(window, WorkflowCommand(L"Destroy", g_guided.disk, g_guided.size, g_guided.serial,
        {}, {}, {}, g_guided.destroyTarget), L"Disk workflow: Destroy");
}

void ContinueGuided(HWND window,
                    bool (*confirmDestroy)(HWND, const wchar_t*, const std::wstring&) = Confirm,
                    void (*runDetectedDestroy)(HWND) = RunDetectedDestroy) {
    if (g_guided.flow == GuidedFlow::OpenHidden || g_guided.flow == GuidedFlow::CreateDirect) {
        if (g_guided.stage == 1) {
            SetDirectMode(true);
            g_guided.stage = 2;
            RunStore(window, {L"list"}, L"List HPA files", true);
        } else {
            ResetGuided();
            SetText(g_status, L"Ready");
            SetText(g_locationLabel, L"Drive offline");
        }
        return;
    }
    if (g_guided.flow == GuidedFlow::DestroyAndExtend) {
        if (g_guided.stage == 0) {
            const std::wstring message = L"PhysicalDrive" + g_guided.disk + L"\nATA serial: " + g_guided.serial +
                L"\nHPA size: " + g_guided.size + L" MiB\n\n"
                L"Erase this vault and reclaim its space? All vault files will be permanently deleted.";
            if (!confirmDestroy(window, L"Erase & reclaim", message)) {
                ResetGuided();
                SetText(g_status, L"Erase cancelled.");
                return;
            }
            g_guided.stage = 1;
            runDetectedDestroy(window);
            return;
        }
        g_tripwireErasePending = g_tripwireEraseVerified = false;
        g_tripwireEraseTarget.clear();
        g_sessionStale = false;
        SetDirectMode(false);
        ClearVaultUi();
        ClearVaultPassword();
        ResetGuided();
        SetText(g_status, L"Vault erased. Full drive capacity restored.");
        SetText(g_locationLabel, L"No active HPA — erasure verified");
        return;
    }
    if (g_guided.flow == GuidedFlow::TripwireErase) {
        g_tripwireErasePending = g_tripwireEraseVerified = false;
        g_tripwireEraseTarget.clear();
        g_sessionStale = g_closePending = g_reconnectPending = false;
        SetDirectMode(false);
        ClearVaultUi();
        ClearVaultPassword();
        ResetGuided();
        SetText(g_status, L"Vault contents erased and verified.");
        SetText(g_locationLabel, L"HPA retained and concealed — normal volume online");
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
        SetText(g_status, L"Vault closed.");
        SetText(g_locationLabel, L"HPA concealed — normal volume online");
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
            L"HPA active — Windows capacity differs; concealment not verified." :
            L"HPA active — power-loss concealment not checked");
    } else if (output.find(L"HPA state: disabled") != std::wstring::npos) {
        SetText(g_locationLabel, L"Full drive capacity visible");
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
                   ImportFilePicker pickImportFile = ChooseImportFile,
                   bool (*confirmTripwire)(HWND) = [](HWND owner) { return ConfirmDestructiveTripwire(owner); }) {
    if (g_busy) return;
    if (id == ID_OPEN_HIDDEN && !IsActionAvailable(id)) return;
    if (g_tripwireErasePending && id == ID_CREATE_TRIPWIRE) return;
    if ((g_direct || g_closePending || g_sessionStale) && (id == ID_NEW_VAULT || (g_direct && id == ID_OPEN_HIDDEN) || id == ID_PLAN ||
        id == ID_CREATE_HPA || id == ID_ONLINE)) {
        MessageBoxW(window, L"Close & conceal the HPA before changing disk modes.",
                    L"Direct editing active", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (!g_direct && (id == ID_VERIFY_VAULT || id == ID_PREVIEW_TEXT || id == ID_MKDIR ||
        id == ID_IMPORT || id == ID_EXPORT || id == ID_EXPORT_ZIP || id == ID_RENAME || id == ID_DELETE || (id == ID_SAVE_AND_HIDE && !g_closePending && !g_sessionStale))) {
        MessageBoxW(window, L"Create or open a vault first.",
                    L"No vault open", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (StartsNewConsoleRound(id) && g_output) SetText(g_output, L"");
    std::wstring disk, serial, size, vaultPath;
    switch (id) {
        case ID_LIST_DISKS:
            RunAsync(window, BuildCommand(ToolPath(L"bin\\nothingthere-ata.exe"), {L"--list"}),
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
                L"Bring the drive online after checking its capacity? Use this only after hiding or erasing the vault."))
                RunWorkflow(window, L"Online", disk, size, serial);
            break;
        case ID_CREATE_HPA:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) && Confirm(window, L"Conceal HPA",
                L"Verify and hide the vault, then bring the normal volume online?")) {
                if (g_vaultPassword.empty() && !g_legacyNoPassword && !PromptVaultPassword(window, false)) break;
                g_directDisk = disk; g_directSerial = serial; g_directSize = size;
                g_guided = {GuidedFlow::SaveAndHide, 1, disk, serial, size};
                RunWorkflow(window, L"Close", disk, size, serial);
            }
            break;
        case ID_DESTROY:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial)) {
                g_guided = {GuidedFlow::DestroyAndExtend, 0, disk, serial, L""};
                RunWorkflow(window, L"DetectDestroy", disk, L"", serial);
            }
            break;
        case ID_NEW_VAULT:
            if (RequireDiskNumber(window, disk) && Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) && Confirm(window, L"Create vault",
                L"Create an encrypted vault? The normal NTFS volume may be shrunk and the drive will go offline.")) {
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
            if (g_legacyNoPassword) {
                MessageBoxW(window, L"Private 7z export requires a vault password. Use Export copy for unencrypted storage.",
                    L"Private archive password required", MB_OK | MB_ICONINFORMATION);
                break;
            }
            const auto selected = ChooseFile(window, true, L"Export vault as encrypted 7z",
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
                SetText(g_status, L"Select a file or folder to rename");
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
                Confirm(window, L"Open vault",
                L"Open this vault? The drive will go offline and its normal volume will be unavailable until you close and hide the vault.")) {
                if (!PromptVaultPassword(window, false)) break;
                g_guided = {GuidedFlow::OpenHidden, 1, disk, serial, L""};
                RunWorkflow(window, L"Open", disk, L"", serial);
            }
            break;
        case ID_SAVE_AND_HIDE:
            if (CloseNeedsPassword() && !PromptVaultPassword(window, false)) break;
            if (g_reconnectPending || g_sessionStale) {
                if (!RequireDiskNumber(window, disk)) break;
                // A reconnect can change the number. The serial and size stay
                // pinned; the workflow checks the saved Windows identity too.
                g_directDisk = disk;
            }
            if (g_tripwireErasePending) { BeginTripwireErase(window); break; }
            g_guided = {GuidedFlow::SaveAndHide, 1, g_directDisk, g_directSerial, g_directSize};
            RunWorkflow(window, L"Close", g_directDisk, g_directSize, g_directSerial);
            break;
        case ID_CREATE_TRIPWIRE: {
            if (!IsActionAvailable(ID_CREATE_TRIPWIRE)) break;
            if (!CanRenameInline()) break;
            const auto destination = NewVaultTripwirePath();
            if (confirmTripwire(window)) runStore(window, {L"create-erase-tripwire", destination},
                L"Create destructive tripwire file", false);
            break;
        }
        case ID_HELP:
            MessageBoxW(window,
                L"1. Detect disks, select the drive, and use Test ATA to check its identity.\n"
                L"2. Choose the HPA size. Plan / shrink check checks available space without changing the drive.\n"
                L"3. Create the vault with a password of at least 12 printable ASCII characters. New vaults are always encrypted.\n"
                L"4. Import and manage files. Changes are saved immediately.\n"
                L"5. Close & hide vault hides the vault and restores access to the normal volume. Reconnect drive power if asked.\n"
                L"6. Open vault reopens the vault. Erase & reclaim permanently erases it and reclaims its space.\n\n"
                L"Keep the hpa-state files with the app. After a crash, the vault may remain exposed; automatic concealment is not provided. Test power-loss concealment on your drive and adapter.",
                L"NothingThere", MB_OK | MB_ICONINFORMATION);
            break;
        case ID_SETUP_HELP:
            MessageBoxW(window,
                L"Automatic resizing requires an MBR USB drive with one healthy primary NTFS partition and no volume encryption. Windows sets the shrink limit.\n\n"
                L"Unformatted (RAW) drives can hold a vault but have no NTFS volume to extend. GPT, dynamic, multi-partition and system drives are unsupported.\n\n"
                L"The app does not format or convert the drive. A failed operation leaves the drive offline where its identity can be verified. Completed shrinking is not undone automatically.",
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

    g_settingsGroup = AddControl(window, L"BUTTON", L"Drive settings", BS_GROUPBOX,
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
        L"No vault open", SS_LEFT,
        36, 151, 1125, 22);
    AddTip(detect, L"Populates the disk dropdown. Select the drive by its model, capacity and connection type.");
    AddTip(g_disk, L"Choose a detected disk. Expand the dropdown to see its model, capacity, bus and reported serial.");
    AddTip(test, L"Sends read-only ATA IDENTIFY and native-capacity queries. A PASS fills the ATA serial field.");
    AddTip(help, L"Vault setup and recovery help. F11 toggles fullscreen; Escape exits fullscreen.");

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
    AddTallButton(vault, L"CREATE VAULT", 25, 20, 330, ID_NEW_VAULT);
    AddTallButton(vault, L"OPEN VAULT", 370, 20, 225, ID_OPEN_HIDDEN);
    AddTallButton(vault, L"CLOSE && HIDE VAULT", 610, 20, 285, ID_SAVE_AND_HIDE, true);
    AddTallButton(vault, L"VERIFY FILES", 910, 20, 217, ID_VERIFY_VAULT);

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
    AddTip(tripwire, L"Requires an open encrypted vault. Creates bait that permanently erases ALL vault contents when read or exported.");
    AddTip(createFolder, L"Creates New Folder (or a numbered name) in the selected folder or selected file's parent; no selection uses the root.");
    AddTip(import, L"Choose a file to import into the selected folder or selected file's parent; no selection uses the root. Existing files require replacement confirmation.");
    HWND rename = AddButton(vault, L"Rename", 695, firstActionRow + actionRowStep, 211, ID_RENAME, false, actionButtonHeight);
    AddTip(rename, L"Rename the selected file or folder. You can also double-click its name.");
    AddButton(vault, L"Delete", 916, firstActionRow + actionRowStep, 211, ID_DELETE, true, actionButtonHeight);
    AddButton(vault, L"View / edit text", 695, firstActionRow + 2 * actionRowStep, 432, ID_PREVIEW_TEXT, false, actionButtonHeight);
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
    HWND destroy = AddButton(advanced, L"Erase && reclaim", 595, 125, 240, ID_DESTROY, true);
    HWND prepHelp = AddButton(advanced, L"NTFS help", 850, 125, 247, ID_SETUP_HELP);
    AddTip(plan, L"Checks native capacity, supported layout and NTFS shrinkability without resizing the partition.");
    AddTip(conceal, L"Verifies stored files, enables the HPA, refreshes Windows capacity and brings NTFS online only after verification.");
    AddTip(destroy, L"Detects the HPA size, asks for confirmation, then permanently erases the vault and reclaims its space.");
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
            L"The vault is open or concealment is not verified.\n\n"
            L"Use Close & hide vault before exiting. If it fails, follow the recovery instructions and retry.",
            L"Close & hide vault before exiting", MB_OK | MB_ICONWARNING);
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
            SetText(g_sessionLabel,L"Waiting for drive power reconnection");
            SetText(g_locationLabel,L"Reconnect drive power within 60 seconds to resume automatically.");
            SetText(g_status,L"Leave the app open. Do not start another erase.");
            AppendLog(L"\r\nReconnect drive power within 60 seconds. This operation will resume automatically. Leave the app open.\r\n");
            MessageBeep(MB_ICONEXCLAMATION);
            return 0;
        case kResumeSession:
            SetText(g_status, L"Reopening the idle HPA session and verifying the drive before continuing...");
            return 0;
        case kTaskComplete: {
            std::unique_ptr<TaskResult> result(
                reinterpret_cast<TaskResult*>(lParam));
            if (TripwireTriggered(*result) && g_direct) {
                BeginTripwireErase(window);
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
            if (result->exitCode == 0 && result->display == L"Disk workflow: TripwireErase" && !TripwireErasureVerified(*result)) {
                result->exitCode = 1;
                output += L"\r\nVault operation did not return verified completion. File access remains blocked.\r\n";
            }
            const bool pendingTripwire = CapturePendingTripwire(*result, output);
            if (result->exitCode == 0 && g_guided.flow == GuidedFlow::DestroyAndExtend &&
                g_guided.stage == 0 && !CaptureDestroyPlan(*result, output)) {
                result->exitCode = 1;
                output += L"\r\nNo unambiguous destruction target was returned. No erasure was started.\r\n";
            }
            if (g_guided.flow == GuidedFlow::SaveAndHide || g_guided.flow == GuidedFlow::DestroyAndExtend ||
                g_guided.flow == GuidedFlow::TripwireErase)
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
                AppendLog(FormatConsoleOutput(*result, recovery, true));
                WriteAuditLog(recovery);
            }
            AppendLog(FormatConsoleOutput(*result, output));
            const std::wstring conclusion = L"\r\n[exit code " +
                std::to_wstring(result->exitCode) + L"]\r\n";
            AppendLog(L"\r\n");
            WriteAuditLog(result->display + L"\r\n" + output + conclusion);
            SetBusy(false, result->exitCode == 0 ? L"Done" : L"Operation failed — see Console");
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
                const bool reconnect = result->display.rfind(L"Disk workflow:", 0) == 0 &&
                    HasOutputLine(result->output, "NTH_RECONNECT_REQUIRED");
                if (CaptureFailedOpenRecovery(*result, output)) {
                    // The workflow reports whether restoring the saved boundary completed.
                } else if (sessionLost || interruptedWrite) {
                    EndStaleDirectSession(interruptedWrite);
                } else if (pendingTripwire || g_guided.flow == GuidedFlow::TripwireErase) {
                    g_closePending = true;
                    g_tripwireEraseVerified = g_tripwireEraseVerified || TripwireErasureVerified(*result);
                    g_reconnectPending = reconnect;
                    SetDirectMode(false);
                    ClearVaultUi();
                    ClearVaultPassword();
                    SetText(g_sessionLabel, g_tripwireEraseVerified ? L"Vault erase verified — Close pending" : L"Tripwire erasure incomplete");
                    SetText(g_locationLabel, reconnect ? L"Drive offline. Reconnect drive power." : L"File access is blocked.");
                    SetText(g_status, reconnect ? L"Reconnect drive power, detect and select the drive, then retry Close & hide vault" :
                        g_tripwireEraseVerified ? L"Retry Close & hide vault to verify drive capacity" :
                        L"Retry Close & hide vault to finish erasure and concealment");
                } else if (g_guided.flow == GuidedFlow::SaveAndHide) {
                    // SET MAX may have succeeded even though Windows verification failed.
                    // Do not keep a direct-edit session open against concealed sectors.
                    g_closePending = true;
                    g_reconnectPending = reconnect || output.find(L"persistent SET MAX per power cycle") != std::wstring::npos;
                    SetDirectMode(false);
                    ClearVaultUi();
                    SetText(g_sessionLabel, L"Close incomplete — concealment not verified");
                    SetText(g_locationLabel, reconnect ? L"Capacity setting saved. Reconnect drive power. Drive offline." :
                        L"Drive left offline where its identity could be verified. See Console.");
                    SetText(g_status, reconnect ? L"Reconnect the drive, detect and select it, then retry Close & hide vault" :
                        L"Close incomplete - inspect the output before proceeding");
                } else if (g_guided.flow == GuidedFlow::DestroyAndExtend &&
                    output.find(L"NTH_RECLAIM_PENDING") != std::wstring::npos) {
                    SetText(g_sessionLabel,L"Reclamation paused — vault already erased");
                    SetText(g_locationLabel,L"Reconnect if instructed, then retry Erase & reclaim. The app is no longer waiting.");
                    SetText(g_status,L"Retrying verifies erasure and reclaims space without another erase");
                }
                ResetGuided();
                if (savedText && g_textEditor) {
                    SendDlgItemMessageW(g_textEditor, IDC_TEXT_BODY, EM_SETREADONLY, !g_direct, 0);
                    EnableWindow(GetDlgItem(g_textEditor, IDOK), g_direct);
                }
                MessageBoxW(savedText && g_textEditor ? g_textEditor : window, interruptedWrite ? L"The write was interrupted. Your changes may already be saved.\n\nReopen the vault and check them before retrying. The vault may still be exposed. Do not create a replacement vault." :
                    sessionLost ? L"The editing session ended before this operation started.\n\nDetect and select the reconnected drive, then use Open vault. Do not create a replacement vault." :
                    reconnect ? L"The capacity setting was saved, but Windows still reports the old size. The drive is offline.\n\nReconnect drive power, detect and select it, then retry the same operation. Do not create a replacement vault." :
                    savedText ? L"Save failed. Your draft is still open. See Console for details." :
                    g_tripwireEraseVerified ? L"Vault contents were erased and verified. Close is still pending. See Console, then retry Close & hide vault." :
                    g_tripwireErasePending ? L"Erasure or concealment is incomplete. See Console, then retry Close & hide vault. Do not create a replacement vault." :
                    unlockLocked ? L"Unlock temporarily locked. See Console for the unlock time." :
                    FailureSummary(*result).c_str(),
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
        L"NothingThere",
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
