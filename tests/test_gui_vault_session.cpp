// Exercise the real GUI state transitions using hidden controls. No button is
// clicked, no subprocess is launched, and no physical disk API is called.
#define NTH_MEMORY_TESTING
#include "../src/nothingthere_gui.cpp"
#include <shlobj.h>
#include <cstring>
#include <iostream>
#include <stdexcept>

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void TestConsoleCopy() {
    TaskResult operation;
    operation.exitCode = 0;
    operation.display = L"Disk workflow: Open";
    const auto raw = L"[Open] Taking disk offline\r\nATA IDENTIFY transport: SAT\n"
        L"Type exactly 'RESTORE NATIVE PHYSICALDRIVE1' to continue: VERDICT: PASS - ATA IDENTIFY verified 100 sectors.\n"
        L"NTH_SESSION_TARGET " + std::wstring(64, L'A') + L"\nNTH_VAULT_SIZE_MIB 120\n";
    const auto shown = FormatConsoleOutput(operation, raw);
    Check(shown.find(L"Taking disk offline") != std::wstring::npos && shown.find(L"120 MiB") != std::wstring::npos &&
        shown.find(L"Drive capacity verified.") != std::wstring::npos, "console lost progress, verified size or success");
    for (const auto* internal : {L"NTH_", L"ATA IDENTIFY transport", L"Type exactly", L"[Open]"})
        Check(shown.find(internal) == std::wstring::npos, "routine console leaked internal control or transport text");
    Check(FormatConsoleOutput(operation,
        L"VERDICT: PASS - ATA IDENTIFY verified 100 sectors.\nCAPACITY REFRESH PASS - capacity matches.\n") ==
        L"Drive capacity verified.\n", "console repeated consecutive capacity confirmations");
    Check(ReadSessionTarget(std::string("NTH_SESSION_TARGET ") + std::string(64, 'A') + "\n") == std::wstring(64, L'A'),
        "presentation changes broke raw session parsing");
    operation.display = L"Disk workflow: Destroy";
    const std::wstring refreshed = L"Capacity refresh requires adapter re-enumeration: Backend failed (106): ATA IDENTIFY transport: SAT\n"
        L"CAPACITY VERIFICATION FAILED: stale capacity\nWARNING: preserve this unexpected warning\n"
        L"[Destroy] Cycling selected USB storage port to refresh capacity\nNTH_DISK_NUMBER 6\nNTH_RECLAIM_PENDING\n";
    const auto recovered = FormatConsoleOutput(operation, refreshed);
    Check(recovered.find(L"Refreshing drive capacity...") != std::wstring::npos &&
        recovered.find(L"CAPACITY VERIFICATION FAILED") == std::wstring::npos &&
        recovered.find(L"preserve this unexpected warning") != std::wstring::npos &&
        recovered.find(L"Disk 6") != std::wstring::npos && recovered.find(L"Reclamation pending") != std::wstring::npos,
        "refresh hid a warning, lost reconnection details or showed a recovered failure");
    operation.exitCode = 1;
    Check(FormatConsoleOutput(operation, refreshed).find(L"CAPACITY VERIFICATION FAILED") != std::wstring::npos,
        "failed capacity verification was hidden");
    Check(FormatConsoleOutput(operation,
        L"Type exactly 'DESTROY HPA PHYSICALDRIVE1' to continue: Erasure failed. Keep the drive offline.\n") ==
        L"Erasure failed. Keep the drive offline.\n", "confirmation filtering discarded a same-line failure");
    TaskResult diagnostics;
    diagnostics.exitCode = 0;
    diagnostics.display = L"Inspect ATA / HPA on PhysicalDrive1";
    Check(FormatConsoleOutput(diagnostics, raw) == raw, "explicit ATA diagnostics were filtered");
    diagnostics.directSource = true;
    diagnostics.display = L"View concealed text file /notes.txt";
    Check(FormatConsoleOutput(diagnostics, raw) == raw, "successful preview content was rewritten");
    diagnostics.parseVaultList = true;
    const auto files = FormatConsoleOutput(diagnostics,
        L"FILE 12 /notes.txt\nStorage space: 2/2048 sectors allocated, 2046 sectors free (1047552 bytes).\nWARNING: keep this warning\n");
    Check(files.find(L"/notes.txt") == std::wstring::npos && files.find(L"Free space: 1047552 bytes.") != std::wstring::npos &&
        files.find(L"WARNING: keep this warning") != std::wstring::npos,
        "file-list summary duplicated file names or lost capacity information or warnings");
    operation.display = L"Disk workflow: Open";
    operation.output = "NTH_PASSWORD_REJECTED\n";
    const auto passwordFailure = FailureSummary(operation);
    Check(passwordFailure.find(L"password") != std::wstring::npos && passwordFailure.find(L"damaged") != std::wstring::npos,
        "password failure summary lost its ambiguity about damaged vault data");
    operation.output.clear();
    Check(FailureSummary(operation).find(L"Open vault failed") != std::wstring::npos, "popup did not name the failed operation");
    Check(TaskTitle(L"Disk workflow: DetectDestroy") == L"Detect HPA size", "console exposed an internal action name");
    Check(TaskTitle(L"Disk workflow: TripwireErase") == L"Processing vault", "task banner announced erasure before verification");
    TaskResult tripwire;
    tripwire.display = L"Disk workflow: TripwireErase";
    tripwire.exitCode = 0;
    tripwire.output = "[TripwireErase] Erasing complete reserved region\n";
    Check(!TripwireErasureVerified(tripwire) &&
        FormatConsoleOutput(tripwire, Utf8ToWide(tripwire.output)).find(L"erased and verified") == std::wstring::npos,
        "unverified tripwire result claimed that contents were gone");
    tripwire.output += "NTH_TRIPWIRE_ERASED\n";
    Check(TripwireErasureVerified(tripwire) && FormatConsoleOutput(tripwire, Utf8ToWide(tripwire.output)) ==
        L"Vault contents erased and verified.\r\n", "verified completion did not produce the final erase notice");
    tripwire.exitCode = 1;
    Check(FormatConsoleOutput(tripwire, Utf8ToWide(tripwire.output)).find(L"Concealment is incomplete") != std::wstring::npos,
        "post-erase concealment failure was hidden");
    tripwire.output = "NTH_TRIPWIRE_ERASED extra\nWrite failed\n";
    Check(!TripwireErasureVerified(tripwire) && FormatConsoleOutput(tripwire, Utf8ToWide(tripwire.output)).find(L"incomplete") != std::wstring::npos,
        "failed or malformed completion marker was accepted");
    tripwire.output = "NTH_TRIPWIRE_ERASED\n";
    tripwire.display = L"View concealed text file /notes.txt";
    Check(!TripwireErasureVerified(tripwire), "file output supplied erasure verification");
}

bool destroyConfirmationAccepted{};
int detectedDestroyCalls{};
std::wstring detectedDestroyMessage;
bool CaptureDestroyConfirmation(HWND, const wchar_t*, const std::wstring& message) {
    detectedDestroyMessage = message;
    return destroyConfirmationAccepted;
}
void CaptureDetectedDestroy(HWND) {
    ++detectedDestroyCalls;
    Check(g_guided.stage == 1 && g_guided.size == L"120" &&
        g_guided.destroyTarget == std::wstring(64, L'A'), "confirmed destruction lost detected bounds");
}

void TestDestroyDetection(HWND parent) {
    TaskResult plan;
    plan.exitCode = 0;
    plan.display = L"Disk workflow: DetectDestroy";
    const auto target = std::wstring(64, L'A');
    const auto output = L"NTH_DESTROY_SIZE_MIB 120\r\nNTH_DESTROY_TARGET " + target + L"\r\n";
    const auto command = WorkflowCommand(L"DetectDestroy", L"1", L"", L"ATA-FIXTURE");
    Check(command.find(L"-SizeMiB") == std::wstring::npos && command.find(L"-Confirmed") == std::wstring::npos,
        "read-only detection requires a manual size or destructive approval");
    for (const auto& bad : {std::wstring{}, std::wstring(L"NTH_DESTROY_SIZE_MIB 0\nNTH_DESTROY_TARGET ") + target,
            std::wstring(L"NTH_DESTROY_SIZE_MIB 131072\nNTH_DESTROY_TARGET ") + target,
            std::wstring(L"NTH_DESTROY_SIZE_MIB 120x\nNTH_DESTROY_TARGET ") + target,
            std::wstring(L"NTH_DESTROY_SIZE_MIB 120\n"), output + L"NTH_DESTROY_SIZE_MIB 120\n",
            output + L"NTH_DESTROY_TARGET " + target + L"\n",
            std::wstring(L"NTH_DESTROY_SIZE_MIB 120\nNTH_DESTROY_TARGET xyz\n")}) {
        g_guided = {GuidedFlow::DestroyAndExtend, 0, L"1", L"ATA-FIXTURE", L""};
        Check(!CaptureDestroyPlan(plan, bad) && g_guided.size.empty() && g_guided.destroyTarget.empty(),
            "invalid detection result authorized destruction");
    }
    g_guided = {GuidedFlow::DestroyAndExtend, 0, L"1", L"ATA-FIXTURE", L""};
    auto failed = plan;
    failed.exitCode = 1;
    Check(!CaptureDestroyPlan(failed, output), "failed detection authorized destruction");
    failed = plan;
    failed.display = L"View concealed text file /test.txt";
    Check(!CaptureDestroyPlan(failed, output), "file contents supplied a destruction target");
    for (const bool accepted : {false, true}) {
        g_guided = {GuidedFlow::DestroyAndExtend, 0, L"1", L"ATA-FIXTURE", L""};
        SetText(g_size, L"512");
        Check(CaptureDestroyPlan(plan, output) && g_guided.size == L"120", "creation size overrode destruction detection");
        destroyConfirmationAccepted = accepted;
        detectedDestroyCalls = 0;
        ContinueGuided(parent, CaptureDestroyConfirmation, CaptureDetectedDestroy);
        Check(detectedDestroyCalls == (accepted ? 1 : 0), "destruction did not respect confirmation/cancellation");
        Check(detectedDestroyMessage.find(L"120 MiB") != std::wstring::npos &&
            detectedDestroyMessage.find(L"PhysicalDrive1") != std::wstring::npos &&
            detectedDestroyMessage.find(L"ATA-FIXTURE") != std::wstring::npos &&
            detectedDestroyMessage.find(L"permanently deleted") != std::wstring::npos,
            "confirmation omitted detected size, drive identity or permanent-deletion warning");
        if (accepted) {
            const auto erase = WorkflowCommand(L"Destroy", L"1", L"120", L"ATA-FIXTURE", {}, {}, {}, target);
            Check(erase.find(L"-DestroyTarget") != std::wstring::npos && erase.find(target) != std::wstring::npos,
                "confirmed command did not pin its detection target");
        } else Check(g_guided.flow == GuidedFlow::None, "cancelled destruction retained a runnable flow");
    }
    ResetGuided();
}

HDROP MakeDrop(const std::vector<std::wstring>& files, POINT point, bool nonClient = false) {
    std::wstring names;
    for (const auto& file : files) { names += file; names.push_back(L'\0'); }
    names.push_back(L'\0');
    HGLOBAL memory = GlobalAlloc(GHND, sizeof(DROPFILES) + names.size() * sizeof(wchar_t));
    Check(memory != nullptr, "allocate Shell drop fixture");
    auto* drop = static_cast<DROPFILES*>(GlobalLock(memory));
    Check(drop != nullptr, "lock Shell drop fixture");
    drop->pFiles = sizeof(DROPFILES);
    drop->pt = point;
    drop->fNC = nonClient;
    drop->fWide = TRUE;
    std::memcpy(reinterpret_cast<BYTE*>(drop) + sizeof(DROPFILES), names.data(), names.size() * sizeof(wchar_t));
    GlobalUnlock(memory);
    return reinterpret_cast<HDROP>(memory);
}

std::vector<std::wstring> renameArguments;
void CaptureRename(HWND, const std::vector<std::wstring>& arguments, const std::wstring&, bool) {
    renameArguments = arguments;
}

void SelectVaultRow(int row) {
    ListView_SetItemState(g_vaultList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (row >= 0)
        ListView_SetItemState(g_vaultList, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

// Existing action tests deliberately exercise every path. Open their fixture
// folders explicitly; hierarchy tests below exercise the root-only default.
void PopulateExpandedVaultList(const std::wstring& output) {
    PopulateVaultList(output);
    for (const auto& entry : g_vaultEntries)
        if (entry.type == L"DIR") g_expandedVaultFolders.insert(entry.path);
    RenderVaultList(SelectedVaultPath());
}

int replacementPrompts{};
bool replacementAccepted{};
std::wstring replacementPath;
bool CaptureReplacement(HWND, const std::wstring& path) {
    ++replacementPrompts;
    replacementPath = path;
    return replacementAccepted;
}

std::optional<std::wstring> importFileSelection;
int importPickerCalls{};
bool clearSelectionOnImportPick{};
std::optional<std::wstring> CaptureImportFile(HWND) {
    ++importPickerCalls;
    if (clearSelectionOnImportPick) SelectVaultRow(-1);
    return importFileSelection;
}

void TestSelectionDestinations(HWND parent, const std::wstring& source) {
    const auto filename = source.substr(source.find_last_of(L'\\') + 1);
    const std::wstring entries = L"DIR 0 /one\nDIR 0 /one/nested\nFILE 4 /one/nested/read me.txt\n"
        L"FILE 4 /root.txt\nDIR 0 /caf\u00e9 folder\nFILE 4 /caf\u00e9 folder/read me.txt\n";
    PopulateExpandedVaultList(entries);
    const std::vector<std::pair<int, std::wstring>> cases{
        {-1, L""}, {0, L"/one"}, {1, L"/one/nested"}, {2, L"/one/nested"},
        {3, L""}, {4, L"/caf\u00e9 folder"}, {5, L"/caf\u00e9 folder"}};
    importFileSelection = source;
    for (const auto& item : cases) {
        SelectVaultRow(item.first);
        const auto originalSelection = SelectedVaultPath();
        renameArguments.clear();
        HandleCommand(parent, ID_MKDIR, CaptureRename);
        Check(renameArguments == std::vector<std::wstring>{L"mkdir", item.second + L"/New Folder"},
            "Create folder did not use the selected directory or file's parent");
        Check(SelectedVaultPath() == originalSelection,
            "creation changed selection before the backend completed");
        renameArguments.clear(); replacementPrompts = 0; importPickerCalls = 0;
        HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
        Check(renameArguments == std::vector<std::wstring>{L"put", source, item.second + L"/" + filename},
            "Browse import did not preserve the source name or use the selected parent");
        Check(replacementPrompts == 0, "new import requested replacement confirmation");
        Check(importPickerCalls == 1, "Import file did not open the picker exactly once");
    }

    importFileSelection = std::nullopt;
    renameArguments.clear(); replacementPrompts = 0;
    SetText(g_output, L"Keep existing output");
    HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
    Check(renameArguments.empty() && replacementPrompts == 0 && GetText(g_output) == L"Keep existing output",
        "cancelling the picker imported a stale file, prompted or cleared the output");
    importFileSelection = source;
    SelectVaultRow(1);
    clearSelectionOnImportPick = true;
    HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
    clearSelectionOnImportPick = false;
    Check(renameArguments == std::vector<std::wstring>{L"put", source, L"/one/nested/" + filename},
        "file picker changed the destination selected when Import file was clicked");

    PopulateExpandedVaultList(entries + L"DIR 0 /New Folder\nFILE 1 /New Folder (2)\nDIR 0 /New Folder (4)\n"
        L"DIR 0 /one/New Folder (2)\nDIR 0 /one/nested/New Folder\n");
    SelectVaultRow(-1);
    HandleCommand(parent, ID_MKDIR, CaptureRename);
    Check(renameArguments == std::vector<std::wstring>{L"mkdir", L"/New Folder (3)"},
        "folder numbering failed to skip occupied names or reuse the first free number");
    SelectVaultRow(0);
    HandleCommand(parent, ID_MKDIR, CaptureRename);
    Check(renameArguments == std::vector<std::wstring>{L"mkdir", L"/one/New Folder"},
        "names in other directories or numbered siblings blocked the base name");
    SelectVaultRow(2);
    HandleCommand(parent, ID_MKDIR, CaptureRename);
    Check(renameArguments == std::vector<std::wstring>{L"mkdir", L"/one/nested/New Folder (2)"},
        "nested folder numbering did not begin with (2)");
    PopulateExpandedVaultList(L"FILE 0 /new folder\nDIR 0 /NEW FOLDER (2)\n");
    SelectVaultRow(-1);
    Check(NewVaultFolderPath() == L"/New Folder (3)", "Windows-style naming ignored case or a file collision");

    PopulateExpandedVaultList(entries + L"FILE 4 /one/" + filename + L"\n");
    SelectVaultRow(0);
    replacementAccepted = false; replacementPrompts = 0; renameArguments.clear();
    HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
    Check(renameArguments.empty() && replacementPrompts == 1 && replacementPath == L"/one/" + filename,
        "cancelled replacement wrote a file or targeted the wrong path");
    replacementAccepted = true; replacementPrompts = 0;
    HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
    Check(renameArguments == std::vector<std::wstring>{L"put", source, L"/one/" + filename} && replacementPrompts == 1,
        "confirmed replacement did not import into the selected folder");
    PopulateExpandedVaultList(entries + L"DIR 0 /one/" + filename + L"\n");
    SelectVaultRow(0); renameArguments.clear(); replacementPrompts = 0;
    HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
    Check(renameArguments.empty() && replacementPrompts == 0, "import replaced a folder with a file");
    importFileSelection = source + L".missing";
    HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
    Check(renameArguments.empty(), "Browse imported a missing source file");

    PopulateExpandedVaultList(entries);
    SelectVaultRow(2);
    HandleCommand(parent, ID_PREVIEW_TEXT, CaptureRename);
    Check(renameArguments == std::vector<std::wstring>{L"edit-text", L"/one/nested/read me.txt"},
        "preview did not use the highlighted file");
    std::wstring selected;
    Check(RequireVaultSelection(selected, true) && selected == L"/one/nested/read me.txt",
        "file export selection lost the selected path");
    SelectVaultRow(1);
    Check(RequireVaultSelection(selected) && selected == L"/one/nested",
        "delete selection could not target a folder");
    renameArguments.clear();
    HandleCommand(parent, ID_PREVIEW_TEXT, CaptureRename);
    Check(renameArguments.empty(), "preview attempted to open a folder");
    SelectVaultRow(-1);
    for (const int id : {ID_PREVIEW_TEXT, ID_EXPORT, ID_DELETE}) {
        HandleCommand(parent, id, CaptureRename);
        Check(renameArguments.empty(), "selection-based action used a stale path without a selection");
    }
    for (const auto& item : cases) {
        PopulateExpandedVaultList(entries);
        SelectVaultRow(item.first);
        const auto selectedBefore = SelectedVaultPath();
        auto refreshed = entries;
        for (int number = 1; number <= 3; ++number) {
            const auto path = item.second + L"/New Folder" +
                (number == 1 ? L"" : L" (" + std::to_wstring(number) + L")");
            HandleCommand(parent, ID_MKDIR, CaptureRename);
            Check(renameArguments == std::vector<std::wstring>{L"mkdir", path},
                "consecutive folder creation changed destination or numbering");
            refreshed += L"DIR 0 " + path + L"\n";
            PopulateExpandedVaultList(refreshed); // Successful backend refresh.
            Check(SelectedVaultPath() == selectedBefore,
                "creation highlighted the new folder instead of retaining the original selection");
        }
    }
    importFileSelection = source;
    importPickerCalls = 0;
    for (int blocked = 0; blocked < 4; ++blocked) {
        g_busy = blocked == 0; g_closePending = blocked == 1;
        g_sessionStale = blocked == 2; g_currentTab = blocked == 3 ? 1 : 0;
        renameArguments.clear();
        HandleCommand(parent, ID_MKDIR, CaptureRename);
        HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
        Check(renameArguments.empty(), "busy, closing, stale or hidden storage accepted a change");
        Check(importPickerCalls == 0, "unavailable storage opened the import picker");
    }
    g_busy = false; g_closePending = false; g_sessionStale = false; g_currentTab = 0;
    PopulateExpandedVaultList(L"");
}

void TestFolderHierarchy(HWND parent, const std::wstring& source) {
    const auto filename = source.substr(source.find_last_of(L'\\') + 1);
    const std::wstring entries = L"DIR 0 /alpha\nDIR 0 /alpha/nested\n"
        L"FILE 4 /alpha/nested/shared.txt\nFILE 4 /alpha/a.txt\nFILE 4 /alpha/taken.txt\n"
        L"DIR 0 /alpha/New Folder\nDIR 0 /alpha/New Folder (2)\nFILE 4 /alpha/shared.txt\n"
        L"DIR 0 /beta\nFILE 4 /beta/shared.txt\nFILE 4 /root.txt\nDIR 0 /empty\n"
        L"FILE 4 /alpha/" + filename + L"\n";
    auto nameAt = [](int row) {
        std::array<wchar_t, 512> name{};
        ListView_GetItemText(g_vaultList, row, 0, name.data(), static_cast<int>(name.size()));
        return std::wstring(name.data());
    };
    auto indentAt = [](int row) {
        LVITEMW item{}; item.mask = LVIF_INDENT; item.iItem = row;
        Check(ListView_GetItem(g_vaultList, &item) != FALSE, "get hierarchy indentation");
        return item.iIndent;
    };
    auto clickArrow = [&](const std::wstring& path) {
        const int row = FindVaultRow(path);
        Check(row >= 0, "folder arrow row is missing");
        ListView_EnsureVisible(g_vaultList, row, FALSE);
        SelectVaultRow(row);
        RECT icon{};
        Check(ListView_GetItemRect(g_vaultList, row, &icon, LVIR_ICON), "folder arrow rectangle");
        NMITEMACTIVATE click{};
        click.hdr.hwndFrom = g_vaultList; click.hdr.code = NM_CLICK;
        click.iItem = row; click.iSubItem = 0;
        click.ptAction = {(icon.left + icon.right) / 2, (icon.top + icon.bottom) / 2};
        SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
        Check(!ListView_GetEditControl(g_vaultList), "folder arrow started renaming");
    };
    auto checkRowClicks = [&](const std::wstring& path) {
        const int row = FindVaultRow(path);
        Check(row >= 0, "folder row for selection/rename is missing");
        ListView_EnsureVisible(g_vaultList, row, FALSE);
        const auto expandedBefore = g_expandedVaultFolders;
        for (int column = 0; column < 3; ++column) {
            RECT label{};
            Check(ListView_GetSubItemRect(g_vaultList, row, column, LVIR_LABEL, &label), "folder label rectangle");
            NMITEMACTIVATE click{};
            click.hdr.hwndFrom = g_vaultList; click.hdr.code = NM_CLICK;
            click.iItem = row; click.iSubItem = column;
            click.ptAction = {label.left + 2, (label.top + label.bottom) / 2};
            SelectVaultRow(row); // Native list selection precedes NM_CLICK.
            SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
            Check(SelectedVaultPath() == path && g_expandedVaultFolders == expandedBefore &&
                !ListView_GetEditControl(g_vaultList), "single-clicking a folder row changed expansion or began editing");
            click.hdr.code = NM_DBLCLK;
            SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
            HWND edit = ListView_GetEditControl(g_vaultList);
            Check(edit && g_inlineRenamePath == path && g_expandedVaultFolders == expandedBefore,
                "double-clicking a folder row toggled expansion instead of renaming");
            SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
        }
    };
    ClearVaultUi();
    PopulateVaultList(entries);
    Check(ListView_GetItemCount(g_vaultList) == 4 && g_expandedVaultFolders.empty(),
        "opening storage did not start with only root entries and collapsed folders");
    Check(nameAt(0) == L"alpha" && nameAt(2) == L"root.txt" && FindVaultRow(L"/alpha/nested") == -1,
        "root labels still contain full paths or descendants are initially visible");
    Check(VaultRowText(g_vaultList, FindVaultRow(L"/alpha"), 2) == L"20" &&
        VaultRowText(g_vaultList, FindVaultRow(L"/beta"), 2) == L"4" &&
        VaultRowText(g_vaultList, FindVaultRow(L"/empty"), 2) == L"0",
        "collapsed folder totals omitted descendants, included other folders or counted empty folders");
    checkRowClicks(L"/alpha");
    clickArrow(L"/alpha");
    Check(FindVaultRow(L"/alpha/nested") >= 0 && FindVaultRow(L"/alpha/nested/shared.txt") == -1,
        "expanding a folder did not show just its immediate children");
    Check(indentAt(FindVaultRow(L"/alpha")) == 0 && indentAt(FindVaultRow(L"/alpha/nested")) == 1,
        "folder indentation does not follow its depth");
    checkRowClicks(L"/alpha");
    checkRowClicks(L"/alpha/nested");
    Check(VaultRowText(g_vaultList, FindVaultRow(L"/alpha/nested"), 2) == L"4",
        "nested folder total is incorrect");
    clickArrow(L"/alpha/nested");
    const auto deepPath = L"/alpha/nested/shared.txt";
    Check(nameAt(FindVaultRow(deepPath)) == L"shared.txt" && indentAt(FindVaultRow(deepPath)) == 2,
        "nested file label or indentation is incorrect");
    clickArrow(L"/beta");
    Check(nameAt(FindVaultRow(L"/beta/shared.txt")) == nameAt(FindVaultRow(deepPath)),
        "identical basenames should remain displayable in different folders");
    SelectVaultRow(FindVaultRow(deepPath));
    Check(SelectedVaultPath() == deepPath && SelectedVaultDirectory() == L"/alpha/nested",
        "short labels lost their full source path or parent directory");
    renameArguments.clear();
    HandleCommand(parent, ID_PREVIEW_TEXT, CaptureRename);
    Check(renameArguments == std::vector<std::wstring>{L"edit-text", deepPath}, "preview used a basename as its source");
    importFileSelection = source;
    HandleCommand(parent, ID_IMPORT, CaptureRename, CaptureReplacement, CaptureImportFile);
    Check(renameArguments == std::vector<std::wstring>{L"put", source, L"/alpha/nested/" + filename},
        "import used an incorrect parent for a nested selected file");
    HandleCommand(parent, ID_RENAME);
    HWND edit = ListView_GetEditControl(g_vaultList);
    Check(edit && GetText(edit) == L"shared.txt" && g_inlineRenamePath == deepPath,
        "hierarchical row did not use native basename editing with a full stored path");
    SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);

    PopulateVaultList(entries + L"FILE 2 /beta/new.txt\n");
    Check(SelectedVaultPath() == deepPath && FindVaultRow(L"/beta/new.txt") >= 0 &&
        g_expandedVaultFolders.count(L"/alpha/nested"), "refresh lost expansion or selected file identity");
    Check(VaultRowText(g_vaultList, FindVaultRow(L"/beta"), 2) == L"6", "folder total did not update after import");
    ToggleVaultFolder(FindVaultRow(L"/alpha"));
    Check(FindVaultRow(deepPath) == -1 && SelectedVaultPath() == L"/alpha",
        "collapsing a selected descendant retained a hidden selection");
    Check(NewVaultFolderPath() == L"/alpha/New Folder (3)", "collapsed children were ignored during folder numbering");
    std::wstring error;
    auto import = PrepareVaultFileImport(source, L"/alpha", error);
    Check(import && import->replacesFile, "collapsed file was ignored during replacement detection");
    Check(!PrepareInlineRename(L"/alpha/a.txt", L"taken.txt", error) && !error.empty(),
        "rename ignored a collapsed destination collision");
    RECT alpha{};
    ListView_GetItemRect(g_vaultList, FindVaultRow(L"/alpha"), &alpha, LVIR_BOUNDS);
    Check(!PrepareVaultMove(L"/beta/shared.txt", POINT{500, (alpha.top + alpha.bottom) / 2}, error) && !error.empty(),
        "move ignored a destination inside a collapsed folder");
    clickArrow(L"/alpha");
    Check(FindVaultRow(deepPath) >= 0, "re-expanding a folder lost its nested expansion state");
    clickArrow(L"/empty");
    Check(g_expandedVaultFolders.count(L"/empty") && FindVaultRow(L"/empty") >= 0,
        "empty folder could not expand safely");

    auto renamed = entries;
    for (std::size_t pos = 0; (pos = renamed.find(L"/alpha", pos)) != std::wstring::npos; pos += 8)
        renamed.replace(pos, 6, L"/renamed");
    RemapExpandedVaultFolders(L"/alpha", L"/renamed");
    g_selectionAfterRefresh = L"/renamed";
    PopulateVaultList(renamed);
    Check(SelectedVaultPath() == L"/renamed" && FindVaultRow(L"/renamed/nested/shared.txt") >= 0 &&
        !g_expandedVaultFolders.count(L"/alpha"), "folder rename lost or retained obsolete expansion paths");
    auto moved = renamed;
    for (std::size_t pos = 0; (pos = moved.find(L"/renamed", pos)) != std::wstring::npos; pos += 13)
        moved.replace(pos, 8, L"/beta/renamed");
    g_expandedVaultFolders.erase(L"/beta");
    RemapExpandedVaultFolders(L"/renamed", L"/beta/renamed");
    g_selectionAfterRefresh = L"/beta/renamed";
    PopulateVaultList(moved);
    Check(SelectedVaultPath() == L"/beta" && FindVaultRow(L"/beta/renamed") == -1 &&
        !g_expandedVaultFolders.count(L"/beta"), "moving a folder automatically expanded its collapsed destination");
    clickArrow(L"/beta");
    Check(FindVaultRow(L"/beta/renamed/nested/shared.txt") >= 0,
        "moving an expanded folder did not preserve descendant expansion");
    Check(VaultRowText(g_vaultList, FindVaultRow(L"/beta"), 2) == L"24" &&
        VaultRowText(g_vaultList, FindVaultRow(L"/beta/renamed"), 2) == L"20",
        "folder move did not update the destination's recursive total");

    ClearVaultUi();
    PopulateVaultList(entries);
    Check(ListView_GetItemCount(g_vaultList) == 4 && g_expandedVaultFolders.empty(),
        "reopening storage retained an earlier session's folder expansions");
    SelectVaultRow(FindVaultRow(L"/alpha"));
    NMLVKEYDOWN key{}; key.hdr.hwndFrom = g_vaultList; key.hdr.code = LVN_KEYDOWN;
    key.wVKey = VK_RIGHT;
    SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&key));
    Check(FindVaultRow(L"/alpha/nested") == -1, "Right key expanded a folder without an arrow click");
    clickArrow(L"/alpha");
    key.wVKey = VK_LEFT;
    SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&key));
    Check(FindVaultRow(L"/alpha/nested") >= 0, "Left key collapsed a folder without an arrow click");
    clickArrow(L"/alpha");
    g_selectionAfterRefresh = L"/alpha/new.txt";
    PopulateVaultList(entries + L"FILE 9 /alpha/new.txt\n");
    Check(FindVaultRow(L"/alpha/new.txt") == -1 && SelectedVaultPath() == L"/alpha" &&
        !g_expandedVaultFolders.count(L"/alpha") && VaultRowText(g_vaultList, FindVaultRow(L"/alpha"), 2) == L"29",
        "import into a collapsed folder expanded it or failed to update its size");
    g_busy = true;
    ToggleVaultFolder(FindVaultRow(L"/alpha"));
    g_busy = false;
    Check(!g_expandedVaultFolders.count(L"/alpha"), "busy storage changed folder expansion");
    ClearVaultUi();
    Check(g_vaultEntries.empty() && g_vaultChildren.empty() && g_expandedVaultFolders.empty(),
        "closing storage retained hidden entries or expansion state");

    PopulateVaultList(L"DIR 999 /container\nDIR 999 /container/nested\nDIR 999 /container/nested/deeper\n"
        L"DIR 999 /container/empty\nFILE 0 /container/empty/zero.txt\nFILE 7 /container/direct.bin\n"
        L"FILE 10737418240 /container/nested/large.bin\nFILE 3 /container/nested/deeper/leaf.bin\n"
        L"DIR 999 /other\nFILE 11 /other/sibling.bin\nFILE 99999 /root.bin\n");
    Check(VaultRowText(g_vaultList, FindVaultRow(L"/container"), 2) == L"10737418250" &&
        VaultRowText(g_vaultList, FindVaultRow(L"/other"), 2) == L"11",
        "folder totals truncated large sizes, double-counted subfolders or included metadata/root files");
    clickArrow(L"/container");
    Check(VaultRowText(g_vaultList, FindVaultRow(L"/container/nested"), 2) == L"10737418243" &&
        VaultRowText(g_vaultList, FindVaultRow(L"/container/empty"), 2) == L"0",
        "recursive folder or empty-file totals are incorrect");
    // Replace the large file, delete the direct file and move the leaf elsewhere.
    PopulateVaultList(L"DIR 0 /container\nDIR 0 /container/nested\nDIR 0 /container/nested/deeper\n"
        L"DIR 0 /container/empty\nFILE 0 /container/empty/zero.txt\nFILE 100 /container/nested/large.bin\n"
        L"DIR 0 /other\nFILE 11 /other/sibling.bin\nFILE 3 /other/leaf.bin\nFILE 99999 /root.bin\n");
    Check(VaultRowText(g_vaultList, FindVaultRow(L"/container"), 2) == L"100" &&
        VaultRowText(g_vaultList, FindVaultRow(L"/container/nested"), 2) == L"100" &&
        VaultRowText(g_vaultList, FindVaultRow(L"/other"), 2) == L"14",
        "refresh retained stale folder totals after replacement, deletion or move");
    ClearVaultUi();
}

void TestFileDrops() {
    struct Fixture {
        std::wstring anchor, text, binary, directory;
        ~Fixture() {
            DeleteFileW(text.c_str()); DeleteFileW(binary.c_str());
            RemoveDirectoryW(directory.c_str()); DeleteFileW(anchor.c_str());
        }
    } fixture;
    wchar_t temp[MAX_PATH]{}, anchor[MAX_PATH]{};
    Check(GetTempPathW(MAX_PATH, temp) && GetTempFileNameW(temp, L"nth", 0, anchor), "temporary drop fixture");
    fixture.anchor = anchor;
    fixture.text = fixture.anchor + L" with spaces.TXT";
    fixture.binary = fixture.anchor + L".bin";
    fixture.directory = fixture.anchor + L".folder.txt";
    for (const auto& path : {fixture.text, fixture.binary}) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        Check(file != INVALID_HANDLE_VALUE, "create drop source");
        CloseHandle(file);
    }
    Check(CreateDirectoryW(fixture.directory.c_str(), nullptr) != FALSE, "create directory drop fixture");
    const auto filename = fixture.text.substr(fixture.text.find_last_of(L'\\') + 1);
    Check((GetWindowLongPtrW(g_vaultList, GWL_EXSTYLE) & WS_EX_ACCEPTFILES) != 0, "list did not register for Shell drops");
    PopulateExpandedVaultList(L"DIR 0 /folder with spaces\r\nDIR 0 /folder with spaces/nested\r\nFILE 4 /existing.txt\r\n");
    Check(VaultRowText(g_vaultList, 0, 0) == L"/folder with spaces", "list truncated folder path at a space");
    Check(VaultRowText(g_vaultList, 1, 0) == L"/folder with spaces/nested", "list retained CR or truncated nested path");
    RECT folder{}, nested{}, file{};
    Check(ListView_GetItemRect(g_vaultList, 0, &folder, LVIR_BOUNDS), "folder row rectangle");
    Check(ListView_GetItemRect(g_vaultList, 1, &nested, LVIR_BOUNDS), "nested row rectangle");
    Check(ListView_GetItemRect(g_vaultList, 2, &file, LVIR_BOUNDS), "file row rectangle");
    POINT folderPoint{5, (folder.top + folder.bottom) / 2};
    POINT nestedPoint{500, (nested.top + nested.bottom) / 2}; // Type/bytes columns also count.
    POINT filePoint{5, (file.top + file.bottom) / 2};
    POINT emptyPoint{20, 210};
    std::wstring error;
    auto prepare = [&](const std::vector<std::wstring>& files, POINT point, bool nonClient = false) {
        return PrepareVaultFileDrop(g_vaultList, MakeDrop(files, point, nonClient), error);
    };
    auto plan = prepare({fixture.text}, emptyPoint);
    Check(plan && plan->front().destination == L"/" + filename && !plan->front().replacesFile, "empty-space drop did not target root");
    Check(plan->front().source == fixture.text, "drop changed the local source path");
    plan = prepare({fixture.text}, folderPoint);
    Check(plan && plan->front().destination == L"/folder with spaces/" + filename, "folder-row drop targeted the wrong directory");
    plan = prepare({fixture.text}, nestedPoint);
    Check(plan && plan->front().destination == L"/folder with spaces/nested/" + filename, "subitem drop missed nested folder");
    // Shell can deliver screen coordinates (fNC=TRUE) even when the actual
    // target is inside the list. Use the recorded point, not the current cursor.
    auto screenPoint = [](POINT point) {
        Check(ClientToScreen(g_vaultList, &point) != FALSE, "convert drop fixture to screen coordinates");
        return point;
    };
    plan = prepare({fixture.text}, screenPoint(emptyPoint), true);
    Check(plan && plan->front().destination == L"/" + filename, "screen-coordinate drop inside empty list space was refused");
    plan = prepare({fixture.text}, screenPoint(folderPoint), true);
    Check(plan && plan->front().destination == L"/folder with spaces/" + filename, "screen-coordinate drop missed folder");
    plan = prepare({fixture.text}, screenPoint(nestedPoint), true);
    Check(plan && plan->front().destination == L"/folder with spaces/nested/" + filename, "screen-coordinate drop missed nested subitem");
    Check(!prepare({fixture.text}, screenPoint(POINT{5, 2}), true), "screen-coordinate header drop accepted");
    Check(!prepare({fixture.text}, screenPoint(POINT{-1, 210}), true), "screen-coordinate outside-list drop accepted");
    // Real Shell payloads need not identify the receiving child's position.
    // The queue's screen position must win even if the payload points at a
    // different, otherwise-valid folder. No physical disk/subprocess is used.
    plan = PrepareVaultFileDrop(g_vaultList, MakeDrop({fixture.text}, POINT{0, 0}), error, screenPoint(folderPoint));
    Check(plan && plan->front().destination == L"/folder with spaces/" + filename, "zero payload coordinates overrode delivery position");
    plan = PrepareVaultFileDrop(g_vaultList, MakeDrop({fixture.text}, folderPoint), error, screenPoint(nestedPoint));
    Check(plan && plan->front().destination == L"/folder with spaces/nested/" + filename, "payload retargeted a drop to the wrong folder");
    plan = PrepareVaultFileDrop(g_vaultList, MakeDrop({fixture.text}, folderPoint), error, screenPoint(emptyPoint));
    Check(plan && plan->front().destination == L"/" + filename, "payload folder overrode a root drop");
    Check(!PrepareVaultFileDrop(g_vaultList, MakeDrop({fixture.text}, folderPoint), error, screenPoint(POINT{5, 2})),
        "invalid delivery at header fell back to a valid payload folder");
    Check(!PrepareVaultFileDrop(g_vaultList, MakeDrop({fixture.text}, folderPoint), error, screenPoint(POINT{-1, 210})),
        "outside delivery fell back to a valid payload folder");
    // Exercise the production queued-message entry point, including freeing the
    // drop handle and invoking the normal import command with the chosen target.
    MSG queuedDrop{};
    queuedDrop.hwnd = g_vaultList;
    queuedDrop.message = WM_DROPFILES;
    queuedDrop.wParam = reinterpret_cast<WPARAM>(MakeDrop({fixture.text}, POINT{0, 0}));
    queuedDrop.pt = screenPoint(nestedPoint);
    renameArguments.clear();
    DispatchGuiMessage(queuedDrop, CaptureRename);
    Check(renameArguments == std::vector<std::wstring>{L"put", fixture.text, L"/folder with spaces/nested/" + filename},
        "queued Explorer import did not use event position to target the nested folder");
    // Negative screen coordinates must also work on monitors left/above primary.
    const HWND root = GetAncestor(g_vaultList, GA_ROOT);
    RECT originalBounds{};
    GetWindowRect(root, &originalBounds);
    SetWindowPos(root, nullptr, -2200, -1200, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    plan = PrepareVaultFileDrop(g_vaultList, MakeDrop({fixture.text}, POINT{0, 0}), error, screenPoint(folderPoint));
    SetWindowPos(root, nullptr, originalBounds.left, originalBounds.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    Check(plan && plan->front().destination == L"/folder with spaces/" + filename, "negative-monitor event position was refused");
    Check(!prepare({fixture.text}, filePoint), "file row accepted as a folder");
    Check(!prepare({fixture.text}, POINT{5, 2}), "header drop accepted");
    Check(!prepare({fixture.text}, POINT{-1, 210}), "outside-list drop accepted");
    Check(!prepare({fixture.text}, emptyPoint, true), "outside screen-coordinate drop accepted");
    Check(!prepare({fixture.text, fixture.text}, emptyPoint), "duplicate batch destinations accepted");
    Check(!prepare({}, emptyPoint), "empty drop accepted");
    plan = prepare({fixture.binary}, emptyPoint);
    const auto binaryName = fixture.binary.substr(fixture.binary.find_last_of(L'\\') + 1);
    Check(plan && plan->front().destination == L"/" + binaryName, "non-text file was refused");
    plan = prepare({fixture.text, fixture.binary}, nestedPoint);
    Check(plan && plan->size() == 2 && plan->at(0).destination == L"/folder with spaces/nested/" + filename &&
        plan->at(1).destination == L"/folder with spaces/nested/" + binaryName,
        "mixed file batch did not target the same nested folder");
    renameArguments.clear();
    SubmitVaultFileImports(root, *plan, CaptureRename, CaptureReplacement);
    Check(renameArguments == std::vector<std::wstring>{L"put-many", fixture.text,
        L"/folder with spaces/nested/" + filename, fixture.binary, L"/folder with spaces/nested/" + binaryName},
        "batch was split into individual imports instead of one capacity-checked backend command");
    plan->at(1).replacesFile = true;
    replacementAccepted = false; replacementPrompts = 0; renameArguments.clear();
    SubmitVaultFileImports(root, *plan, CaptureRename, CaptureReplacement);
    Check(renameArguments.empty() && replacementPrompts == 1,
        "declining a later replacement imported an earlier file");
    replacementAccepted = true;
    SubmitVaultFileImports(root, *plan, CaptureRename, CaptureReplacement);
    Check(!renameArguments.empty() && renameArguments.front() == L"put-many", "accepted batch replacement was not submitted");
    Check(!prepare({fixture.text, fixture.directory}, emptyPoint), "batch containing a directory was accepted");
    Check(!prepare({fixture.text, fixture.binary + L".missing"}, emptyPoint), "batch with a missing later file was accepted");
    Check(!prepare({fixture.directory}, emptyPoint), "directory with .txt suffix accepted");
    Check(!prepare({fixture.text + L".missing.txt"}, emptyPoint), "missing source accepted");
    g_busy = true;
    Check(!prepare({fixture.text}, emptyPoint), "busy session accepted a drop");
    g_busy = false; g_direct = false;
    Check(!prepare({fixture.text}, emptyPoint), "closed session accepted a drop");
    g_direct = true; g_closePending = true;
    Check(!prepare({fixture.text}, emptyPoint), "closing session accepted a drop");
    g_closePending = false; g_sessionStale = true;
    Check(!prepare({fixture.text}, emptyPoint), "stale session accepted a drop");
    g_sessionStale = false; g_currentTab = 1;
    Check(!prepare({fixture.text}, emptyPoint), "hidden storage tab accepted a drop");
    g_currentTab = 0;
    PopulateExpandedVaultList(L"FILE 0 /" + filename + L"\r\n");
    plan = prepare({fixture.text}, emptyPoint);
    Check(plan && plan->front().replacesFile, "existing destination did not require replacement confirmation");
    PopulateExpandedVaultList(L"DIR 0 /" + filename + L"\r\n");
    Check(!prepare({fixture.text}, emptyPoint), "destination folder collision accepted");
    PopulateExpandedVaultList(L"");
    Check(prepare({fixture.text}, emptyPoint).has_value(), "empty list refused root import");
    TestSelectionDestinations(GetAncestor(g_vaultList, GA_ROOT), fixture.binary);
    TestFolderHierarchy(GetAncestor(g_vaultList, GA_ROOT), fixture.binary);
}

void TestInlineRename(HWND parent) {
    PopulateExpandedVaultList(L"DIR 0 /folder with spaces\nDIR 0 /folder with spaces/nested\n"
        L"FILE 4 /folder with spaces/nested/old name.txt\nFILE 4 /folder with spaces/nested/taken.txt\n");
    HWND rename = GetDlgItem(GetParent(g_vaultList), ID_RENAME);
    Check(rename != nullptr, "rename button is missing");
    ListView_SetItemState(g_vaultList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    g_selectionAfterRefresh = L"/folder with spaces/nested/taken.txt";
    SendMessageW(rename, BM_CLICK, 0, 0);
    Check(!ListView_GetEditControl(g_vaultList) && !g_busy,
        "Rename used a stale path when no list entry was selected");
    g_selectionAfterRefresh.clear();
    for (const int row : {2, 1}) { // A file and a nested folder.
        ListView_SetItemState(g_vaultList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetItemState(g_vaultList, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        const auto path = VaultRowText(g_vaultList, row, 0);
        SendMessageW(rename, BM_CLICK, 0, 0);
        HWND buttonEdit = ListView_GetEditControl(g_vaultList);
        Check(buttonEdit && GetParent(buttonEdit) == g_vaultList &&
            GetText(buttonEdit) == path.substr(path.find_last_of(L'/') + 1),
            "Rename button did not open the native editor for the selected entry");
        Check(g_inlineRenamePath == path && SelectedVaultPath() == path,
            "Rename button targeted the path field instead of the highlighted row");
        SendMessageW(buttonEdit, WM_KEYDOWN, VK_ESCAPE, 0);
        Check(!ListView_GetEditControl(g_vaultList) && !g_busy,
            "Rename button edit did not cancel without a disk command");
    }
    // Exercise the real list notification forwarding, including the double click.
    NMITEMACTIVATE click{};
    click.hdr.hwndFrom = g_vaultList;
    click.hdr.code = NM_DBLCLK;
    click.iItem = 2;
    click.iSubItem = 2;
    SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
    HWND edit = ListView_GetEditControl(g_vaultList);
    Check(edit && GetText(edit) == L"old name.txt", "double click did not edit just the file name");
    Check(GetParent(edit) == g_vaultList, "rename is not using the native list-view editor");
    Check(g_inlineRenamePath == L"/folder with spaces/nested/old name.txt", "inline rename lost original path");
    SetText(edit, L"cancelled name.txt");
    SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
    Check(g_inlineRenamePath.empty() && !g_busy, "Escape/cancel retained a pending rename");
    Check(!ListView_GetEditControl(g_vaultList) && !IsWindow(edit), "Escape did not dismiss the native editor");
    Check(VaultRowText(g_vaultList, 2, 0) == L"/folder with spaces/nested/old name.txt", "cancel changed the displayed path");
    click.iItem = 0;
    SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
    edit = ListView_GetEditControl(g_vaultList);
    Check(edit && GetText(edit) == L"folder with spaces", "double click did not edit folder name");
    SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0); // Unchanged name must close without a disk command.
    Check(!ListView_GetEditControl(g_vaultList) && !g_busy, "Enter on an unchanged name did not close cleanly");
    SetFocus(g_vaultList);
    edit = ListView_EditLabel(g_vaultList, 0);
    Check(edit != nullptr, "begin native focus-loss rename test");
    SendMessageW(edit, WM_KILLFOCUS,
        reinterpret_cast<WPARAM>(GetDlgItem(GetParent(g_vaultList), ID_IMPORT)), 0);
    Check(!ListView_GetEditControl(g_vaultList) && !g_busy, "focus loss did not finish an unchanged edit");
    SetFocus(g_vaultList);
    Check(ListView_EditLabel(g_vaultList, 0) != nullptr, "begin native busy-cancellation test");
    SetBusy(true, L"Test busy cancellation");
    Check(g_inlineRenamePath.empty() && !ListView_GetEditControl(g_vaultList), "starting another operation did not cancel label edit");
    click.iItem = 2;
    SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
    Check(!ListView_GetEditControl(g_vaultList), "busy double click allowed editing");
    HandleCommand(parent, ID_RENAME);
    Check(!ListView_GetEditControl(g_vaultList), "busy Rename button allowed editing");
    SetBusy(false, L"Test ready");
    click.iItem = -1;
    SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
    Check(!ListView_GetEditControl(g_vaultList), "empty-space double click edited a stale selection");
    std::wstring error;
    const auto original = L"/folder with spaces/nested/old name.txt";
    auto destination = PrepareInlineRename(original, L"new name.txt", error);
    Check(destination && *destination == L"/folder with spaces/nested/new name.txt", "file rename did not preserve its parent");
    destination = PrepareInlineRename(L"/folder with spaces", L"renamed folder", error);
    Check(destination && *destination == L"/renamed folder", "root folder rename changed parent");
    for (const auto* bad : {L"", L" ", L".", L"..", L"../escape.txt", L"/escape.txt", L"sub\\name.txt", L"bad\nname"})
        Check(!PrepareInlineRename(original, bad, error) && !error.empty(), "invalid name accepted");
    Check(!PrepareInlineRename(original, L"taken.txt", error) && !error.empty(), "file collision accepted");
    Check(!PrepareInlineRename(L"/folder with spaces/nested/old name.txt", L"old name.txt", error) && error.empty(), "unchanged name was not ignored");
    Check(!PrepareInlineRename(original, nullptr, error) && error.empty(), "cancel was not ignored");
    Check(!PrepareInlineRename(L"/missing.txt", L"new.txt", error) && !error.empty(), "missing source accepted");
    g_direct = false;
    Check(!PrepareInlineRename(original, L"new.txt", error), "closed session accepted rename");
    g_direct = true; g_closePending = true;
    Check(!PrepareInlineRename(original, L"new.txt", error), "closing session accepted rename");
    g_closePending = false; g_sessionStale = true;
    Check(!PrepareInlineRename(original, L"new.txt", error), "stale session accepted rename");
    g_sessionStale = false; g_currentTab = 1;
    Check(!PrepareInlineRename(original, L"new.txt", error), "hidden tab accepted rename");
    g_currentTab = 0;
    SelectVaultRow(2);
    g_inlineRenamePath = original;
    renameArguments.clear();
    EndInlineRename(parent, L"new name.txt", CaptureRename);
    Check(renameArguments == std::vector<std::wstring>{L"rename", original, L"/folder with spaces/nested/new name.txt"},
        "inline rename did not submit the expected backend command");
    Check(g_inlineRenamePath.empty(), "submitted rename retained editing state");
    Check(VaultRowText(g_vaultList, 2, 0) == original, "displayed path changed before backend success");
    Check(SelectedVaultPath() == original, "selected path changed before backend success");
    g_selectionAfterRefresh = L"/folder with spaces/nested/new name.txt"; // Successful backend completion selects the destination.
    PopulateExpandedVaultList(L"DIR 0 /folder with spaces\nDIR 0 /folder with spaces/nested\n"
        L"FILE 4 /folder with spaces/nested/new name.txt\n");
    Check(SelectedVaultPath() == L"/folder with spaces/nested/new name.txt", "successful refresh did not select renamed entry");
}

void TestVaultMoves(HWND parent) {
    PopulateExpandedVaultList(L"DIR 0 /one\nDIR 0 /one/child\nDIR 0 /two\nFILE 4 /one/read me.txt\n"
        L"FILE 4 /two/taken.txt\nFILE 4 /root.bin\nDIR 0 /one/child/deep\nDIR 0 /one_more\n");
    auto rowPoint = [](int row) {
        RECT bounds{};
        Check(ListView_GetItemRect(g_vaultList, row, &bounds, LVIR_BOUNDS), "move target row bounds");
        return POINT{500, (bounds.top + bounds.bottom) / 2};
    };
    const int sourceRow = FindVaultRow(L"/one/read me.txt"), targetRow = FindVaultRow(L"/two");
    const POINT one = rowPoint(FindVaultRow(L"/one")), child = rowPoint(FindVaultRow(L"/one/child")),
        two = rowPoint(targetRow), file = rowPoint(sourceRow);
    const POINT deep = rowPoint(FindVaultRow(L"/one/child/deep")),
        similarPrefix = rowPoint(FindVaultRow(L"/one_more")), empty{30, 225};
    std::wstring error;
    auto destination = PrepareVaultMove(L"/one/read me.txt", two, error);
    Check(destination && *destination == L"/two/read me.txt", "file move did not preserve filename and target folder");
    destination = PrepareVaultMove(L"/one/read me.txt", empty, error);
    Check(destination && *destination == L"/read me.txt", "empty-space move did not target root");
    destination = PrepareVaultMove(L"/root.bin", two, error);
    Check(destination && *destination == L"/two/root.bin", "internal move was incorrectly restricted to text files");
    destination = PrepareVaultMove(L"/one", two, error);
    Check(destination && *destination == L"/two/one", "folder move planned the wrong destination");
    destination = PrepareVaultMove(L"/one", similarPrefix, error);
    Check(destination && *destination == L"/one_more/one", "similar folder prefix was mistaken for a child");
    Check(!PrepareVaultMove(L"/one", one, error) && !error.empty(), "folder could move inside itself");
    Check(!PrepareVaultMove(L"/one", child, error) && !error.empty(), "folder could move into its child");
    Check(!PrepareVaultMove(L"/one", deep, error) && !error.empty(), "folder could move into a deeper descendant");
    Check(!PrepareVaultMove(L"/one/read me.txt", one, error) && error.empty(), "same-folder drop was not a no-op");
    Check(!PrepareVaultMove(L"/root.bin", empty, error) && error.empty(), "root-to-root drop was not a no-op");
    for (POINT invalid : {file, POINT{4, 2}, POINT{-10, 80}, POINT{20, 900}})
        Check(!PrepareVaultMove(L"/root.bin", invalid, error) && !error.empty(), "invalid drop target accepted");
    Check(!PrepareVaultMove(L"/missing.txt", two, error), "missing move source accepted");

    // Real notification routing and capture/cancellation without a disk command.
    NMLISTVIEW drag{};
    drag.hdr.hwndFrom = g_vaultList;
    drag.hdr.code = LVN_BEGINDRAG;
    drag.iItem = sourceRow;
    SendMessageW(GetParent(g_vaultList), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&drag));
    Check(g_vaultMoveSource == L"/one/read me.txt" && GetCapture() == g_vaultList, "list drag did not capture the intended source");
    SendMessageW(g_vaultList, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(two.x, two.y));
    Check((ListView_GetItemState(g_vaultList, targetRow, LVIS_DROPHILITED) & LVIS_DROPHILITED) != 0, "valid target folder was not highlighted");
    Check(GetText(g_status).find(L"/two/read me.txt") != std::wstring::npos, "move destination was not shown");
    SendMessageW(g_vaultList, WM_KEYDOWN, VK_ESCAPE, 0);
    Check(g_vaultMoveSource.empty() && GetCapture() != g_vaultList, "Escape did not cancel capture");
    Check(!ListView_GetItemState(g_vaultList, targetRow, LVIS_DROPHILITED), "cancel retained the target highlight");
    Check(BeginVaultMove(sourceRow), "begin move for capture-loss test");
    ReleaseCapture();
    Check(g_vaultMoveSource.empty(), "capture loss did not cancel the move");
    Check(BeginVaultMove(sourceRow), "begin move for invalid release");
    SendMessageW(g_vaultList, WM_LBUTTONUP, 0, MAKELPARAM(-10, 80));
    Check(g_vaultMoveSource.empty() && !g_busy, "outside-list release did not cancel without an operation");
    Check(BeginVaultMove(sourceRow), "begin move for busy cancellation");
    SetBusy(true, L"Test operation");
    Check(g_vaultMoveSource.empty() && GetCapture() != g_vaultList, "operation start did not cancel drag");
    Check(!BeginVaultMove(sourceRow) && !PrepareVaultMove(L"/one/read me.txt", two, error), "busy session allowed a move");
    SetBusy(false, L"Ready");
    g_direct = false;
    Check(!BeginVaultMove(sourceRow), "closed session allowed drag");
    g_direct = true; g_sessionStale = true;
    Check(!BeginVaultMove(sourceRow), "stale session allowed drag");
    g_sessionStale = false; g_closePending = true;
    Check(!BeginVaultMove(sourceRow), "closing session allowed drag");
    g_closePending = false; g_currentTab = 1;
    Check(!BeginVaultMove(sourceRow), "hidden tab allowed drag");
    g_currentTab = 0;
    Check(!BeginVaultMove(-1), "empty drag source accepted");
    Check(BeginVaultMove(sourceRow), "begin successful move");
    renameArguments.clear();
    CompleteVaultMove(parent, two, CaptureRename);
    Check(renameArguments == std::vector<std::wstring>{L"rename", L"/one/read me.txt", L"/two/read me.txt"}, "move did not submit the expected backend command");
    Check(g_vaultMoveSource.empty() && GetCapture() != g_vaultList, "successful drop retained capture");
    Check(VaultRowText(g_vaultList, sourceRow, 0) == L"/one/read me.txt", "drop changed rows before backend success");

    PopulateExpandedVaultList(L"DIR 0 /one\nDIR 0 /two\nFILE 1 /one/a.txt\nFILE 2 /two/a.txt\nDIR 0 /two/one\n");
    Check(!PrepareVaultMove(L"/one/a.txt", rowPoint(FindVaultRow(L"/two")), error) && !error.empty(), "move overwrote an existing file");
    Check(!PrepareVaultMove(L"/one", rowPoint(FindVaultRow(L"/two")), error) && !error.empty(), "move merged an existing folder");
    Check(BeginVaultMove(FindVaultRow(L"/one/a.txt")), "begin move before refreshing");
    PopulateExpandedVaultList(L"DIR 0 /two\n");
    Check(g_vaultMoveSource.empty() && GetCapture() != g_vaultList, "refresh retained a stale move source");
}

void TestDiskDropdown(HWND parent) {
    COMBOBOXINFO diskInfo{sizeof(diskInfo)};
    Check((GetWindowLongPtrW(g_disk, GWL_STYLE) & 3) == CBS_DROPDOWN &&
        GetComboBoxInfo(g_disk, &diskInfo) && diskInfo.hwndItem &&
        (GetWindowLongPtrW(diskInfo.hwndItem, GWL_STYLE) & ES_READONLY),
        "disk selector does not use a native read-only edit field");
    RECT diskBounds{}, serialBounds{};
    GetWindowRect(g_disk, &diskBounds); GetWindowRect(g_serial, &serialBounds);
    Check(diskBounds.top == serialBounds.top && diskBounds.bottom == serialBounds.bottom,
        "disk selector height does not match the other input fields");
    const std::wstring first = L"PhysicalDrive0  bus=NVMe  size=476.94 GiB\r\n"
        L"  vendor=Example  product=System drive  revision=1\r\n  serial=SYSTEM\r\n";
    const std::wstring second = L"PhysicalDrive7  bus=USB  size=55.90 GiB\r\n"
        L"  vendor=Example  product=USB test drive  revision=2\r\n  serial=USB-FIXTURE\r\n";
    auto complete = [&](const std::wstring& display, const std::wstring& output, bool detection) {
        auto result = std::make_unique<TaskResult>();
        result->exitCode = 0;
        result->display = display;
        for (const auto character : output)
            result->output.push_back(static_cast<char>(character)); // ASCII fixtures.
        result->parseDiskList = detection;
        SendMessageW(parent, kTaskComplete, 0, reinterpret_cast<LPARAM>(result.release()));
    };
    complete(L"List physical disks", first + second, true);
    Check(SendMessageW(g_disk, CB_GETCOUNT, 0, 0) == 2, "Detect disks did not populate dropdown");
    Check(SelectedDiskNumber().empty(), "first detection automatically selected a disk");
    Check(g_diskChoices[1].label.find(L"USB test drive") != std::wstring::npos &&
        g_diskChoices[1].label.find(L"55.90 GiB") != std::wstring::npos &&
        g_diskChoices[1].label.find(L"bus=USB") != std::wstring::npos,
        "disk label lacks model, capacity or connection type");
    SendMessageW(g_disk, CB_SETCURSEL, 1, 0);
    const auto displayBeforeTyping = GetText(g_disk);
    SendMessageW(diskInfo.hwndItem, WM_CHAR, L'9', 0);
    Check(GetText(g_disk) == displayBeforeTyping, "disk selector permits manually typed disk numbers");
    std::wstring disk;
    Check(RequireDiskNumber(parent, disk) && disk == L"7", "operation used dropdown row or label as disk number");
    SetText(g_serial, L"OLD-ATA-SERIAL");
    SendMessageW(parent, WM_COMMAND, MAKEWPARAM(ID_DISK, CBN_SELCHANGE), reinterpret_cast<LPARAM>(g_disk));
    Check(GetText(g_serial).empty(), "selecting a drive retained the previous ATA identity");
    complete(L"View concealed text file /disk-list.txt", first, false);
    Check(SendMessageW(g_disk, CB_GETCOUNT, 0, 0) == 2 && SelectedDiskNumber() == L"7",
        "file preview changed disk choices");
    SetText(g_serial, L"CHECK-AGAIN");
    PopulateDiskChoices(second + first);
    Check(SelectedDiskNumber() == L"7" && GetText(g_serial).empty(),
        "refresh failed to preserve the same drive or kept an unchecked ATA identity");
    PopulateDiskChoices(first);
    Check(SelectedDiskNumber().empty(), "disappearing drive selected a different disk");
    SendMessageW(g_disk, CB_SETCURSEL, 0, 0);
    auto replacement = first;
    replacement.replace(replacement.find(L"serial=SYSTEM"), 13, L"serial=REPLACEMENT");
    PopulateDiskChoices(replacement);
    Check(SelectedDiskNumber().empty(), "replacement device inherited selection from an old disk number");
    for (const auto& invalid : {L"PhysicalDrive64  bus=USB\n  vendor=X  product=X  revision=1\n  serial=X\n",
            L"PhysicalDriveoops  bus=USB\n", L"PhysicalDrive1  bus=USB\n", L"No physical disks could be queried.\n"}) {
        PopulateDiskChoices(invalid);
        Check(g_diskChoices.empty() && SelectedDiskNumber().empty(), "invalid or empty detection retained a disk");
    }
    PopulateDiskChoices(first + first);
    Check(g_diskChoices.empty(), "duplicate disk numbers accepted");

    PopulateDiskChoices(second);
    SendMessageW(g_disk, CB_SETCURSEL, 0, 0);
    g_guided = {GuidedFlow::OpenHidden, 1, L"7", L"PINNED-ATA", L"150"};
    SetText(g_serial, L"PINNED-ATA");
    SetDirectMode(true);
    ResetGuided();
    complete(L"List physical disks", first, true);
    Check(!IsWindowEnabled(g_disk) && g_directDisk == L"7" && g_directSerial == L"PINNED-ATA" &&
        GetText(g_serial) == L"PINNED-ATA", "enumeration retargeted or unlocked an active HPA session");
    EndStaleDirectSession();
    SendMessageW(g_disk, CB_SETCURSEL, 0, 0);
    SendMessageW(parent, WM_COMMAND, MAKEWPARAM(ID_DISK, CBN_SELCHANGE), reinterpret_cast<LPARAM>(g_disk));
    Check(GetText(g_serial) == L"PINNED-ATA" && g_directSerial == L"PINNED-ATA",
        "recovery selection discarded the pinned ATA identity");
    CaptureWorkflowDiskNumber(L"NTH_DISK_NUMBER 6\r\n");
    Check(SelectedDiskNumber() == L"6" && g_directDisk == L"6" && g_guided.disk == L"6",
        "workflow could not select a re-enumerated drive missing from the last scan");
    PopulateDiskChoices(L"");
    Check(SelectedDiskNumber().empty() && GetText(g_serial) == L"PINNED-ATA",
        "empty detection retained a stale selection or lost recovery identity");
    g_sessionStale = false;
    ResetGuided();
    SetDirectMode(false);
    SetText(g_serial, L"");
    SetBusy(false, L"Ready");
}

void TestIdleSessionRecovery() {
    Task save;
    save.directSource = true;
    save.sessionTarget = std::string(64, 'A');
    save.command = L"save-text";
    save.standardInput = "unsaved edit";
    save.resumeCommand = L"guarded Open";
    const std::string refusal = "NTH_SESSION_NEEDS_OPEN\r\nNTH_DIRECT_SESSION_INVALID\r\n";
    for (const std::string scenario : {"success", "wrong target", "second refusal"}) {
        const bool verified = scenario != "wrong target";
        int attempts = 0, recoveries = 0;
        TaskResult result;
        RunWithSessionRecovery(save, result, [&](const Task& command, TaskResult& response) {
            if (command.command == save.resumeCommand) {
                ++recoveries;
                Check(command.standardInput.empty(), "draft passed into Open");
                response.exitCode = 0;
                response.output = "NTH_SESSION_TARGET " + (verified ? save.sessionTarget : "wrong") + "\n";
                return;
            }
            Check(command.command == save.command && command.standardInput == save.standardInput, "lost original save request");
            ++attempts;
            const bool completed = attempts == 2 && scenario == "success";
            response.exitCode = completed ? 0 : 2;
            response.output = completed ? "saved" : refusal;
        });
        Check(recoveries == 1 && attempts == (verified ? 2 : 1), "wrong retry count for verified/unverified Open");
        Check((result.exitCode == 0 && result.output == "saved") == (scenario == "success"), "incorrect result after recovery");
    }
    TaskResult failed;
    failed.exitCode = 2;
    failed.output = "NTH_DIRECT_SESSION_INVALID\n";
    Check(!CanResumeFileOperation(save, failed), "generic source failure triggered recovery");
    failed.output = refusal + "NTH_STORE_REOPEN_REQUIRED\n";
    Check(!CanResumeFileOperation(save, failed), "interrupted write became retryable");
    failed.exitCode = 1;
    failed.output = refusal;
    save.display = L"Export all HPA files as private 7z";
    Check(CanResumeFileOperation(save, failed), "ZIP source guard did not permit recovery");
}

std::size_t wipedAllocations{};
bool wipeContainedNonzero{};
const void* expectedWipedAddress{};
bool expectedAddressWiped{};

void ObserveWipedAllocation(const void* memory, std::size_t bytes) {
    ++wipedAllocations;
    const auto* data = static_cast<const unsigned char*>(memory);
    for (std::size_t i = 0; i < bytes; ++i) if (data[i]) wipeContainedNonzero = true;
    if (memory == expectedWipedAddress) expectedAddressWiped = true;
}

void TestSensitiveBuffers() {
    std::array<unsigned char, 64> stackBuffer{};
    stackBuffer.fill(0x5a);
    { nthmem::ScopedWipe clearOnExit(stackBuffer); }
    Check(std::all_of(stackBuffer.begin(), stackBuffer.end(), [](unsigned char c) { return c == 0; }),
        "stack buffer was not overwritten at scope exit");
    wipedAllocations = 0;
    wipeContainedNonzero = false;
    nthmem::onWipedAllocation = ObserveWipedAllocation;
    {
        nthmem::String shortText("secret");
        const auto object = reinterpret_cast<std::uintptr_t>(&shortText);
        const auto buffer = reinterpret_cast<std::uintptr_t>(shortText.data());
        Check(buffer < object || buffer >= object + sizeof(shortText), "short plaintext used inline string storage");
        expectedWipedAddress = shortText.data();
        expectedAddressWiped = false;
        shortText.append("-large-secret", 13);
        shortText.resize(8192, 'X');
        Check(expectedAddressWiped, "growing a sensitive string did not wipe its retired allocation");
        shortText.resize(6);
        const auto capacity = shortText.capacity();
        shortText.clear();
        Check(std::all_of(shortText.data(), shortText.data() + capacity, [](char c) { return c == 0; }),
            "clearing a shortened string left a plaintext tail");
        nthmem::String moved(std::move(shortText));
        shortText += "reused moved-from secret";
        nthmem::WideString wide(4096, L'Z');
        wide = L"short replacement";
        nthmem::Bytes bytes(8192, 0x5a);
        expectedWipedAddress = bytes.data();
        expectedAddressWiped = false;
        bytes.reserve(16384);
        Check(expectedAddressWiped, "growing a sensitive byte buffer did not wipe its retired allocation");
        Task task;
        task.standardInput = "plaintext save draft";
        TaskResult result;
        result.output = "plaintext editor response";
        expectedWipedAddress = result.output.data();
        expectedAddressWiped = false;
    }
    Check(expectedAddressWiped && wipedAllocations >= 8 && !wipeContainedNonzero,
        "sensitive task/string/vector allocations were not zero before release");
    expectedWipedAddress = nullptr;
    nthmem::onWipedAllocation = nullptr;
}

int passwordWarningCount{};
std::wstring passwordWarning;
int WINAPI CapturePasswordWarning(HWND, LPCWSTR text, LPCWSTR, UINT) {
    ++passwordWarningCount;
    passwordWarning = text;
    return IDOK;
}

void TestVaultPasswordDialogs(HWND parent) {
    for (const bool limited : {false, true}) {
        PasswordDialogState state{true};
        const HWND dialog = CreateDialogParamW(g_instance, MAKEINTRESOURCEW(VaultPasswordDialogResource(true)), parent,
            PasswordDialogProcedure, reinterpret_cast<LPARAM>(&state));
        Check(dialog != nullptr, "vault creation dialog did not load");
        SetDlgItemTextW(dialog, IDC_VAULT_PASSWORD, L"Sample vault password");
        RECT client{};
        GetClientRect(dialog, &client);
        for (const int id : {IDC_VAULT_MAX_ATTEMPTS, IDC_VAULT_ATTEMPT_WINDOW, IDC_VAULT_LOCKOUT_MINUTES}) {
            const HWND field = GetDlgItem(dialog, id);
            Check(field && (GetWindowLongPtrW(field, GWL_STYLE) & (WS_VISIBLE | WS_TABSTOP)) ==
                           (WS_VISIBLE | WS_TABSTOP) && IsWindowEnabled(field),
                "creation dialog is missing an editable lockout field");
            RECT bounds{};
            GetWindowRect(field, &bounds);
            MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&bounds), 2);
            Check(bounds.left >= 0 && bounds.top >= 0 && bounds.right <= client.right &&
                  bounds.bottom <= client.bottom, "lockout field is clipped by the dialog");
            Check(GetText(field).empty(), "lockout fields should start blank");
        }
        SetDlgItemTextW(dialog, IDC_VAULT_PASSWORD, L"Sample vault password");
        SetDlgItemTextW(dialog, IDC_VAULT_PASSWORD_CONFIRM, L"Sample vault password");
        if (limited) {
            SetDlgItemTextW(dialog, IDC_VAULT_MAX_ATTEMPTS, L"3");
            SetDlgItemTextW(dialog, IDC_VAULT_ATTEMPT_WINDOW, L"10");
            SetDlgItemTextW(dialog, IDC_VAULT_LOCKOUT_MINUTES, L"5");
        }
        SendMessageW(dialog, WM_COMMAND, IDOK, 0);
        Check(!state.password.empty() && GetText(GetDlgItem(dialog, IDC_VAULT_PASSWORD)).empty(),
            "vault creation did not accept and clear the password field");
        DestroyWindow(dialog);
        Check(state.unlock.maxAttempts == (limited ? 3u : 0u) &&
              state.unlock.attemptWindowMinutes == (limited ? 10u : 0u) &&
              state.unlock.lockoutMinutes == (limited ? 5u : 0u),
            "lockout settings did not match the submitted fields");
        const auto command = WorkflowCommand(L"Create", L"1", L"64", L"ATA-FIXTURE", {}, state.unlock);
        Check((command.find(L"-MaxUnlockAttempts") != std::wstring::npos) == limited &&
              (command.find(L"-AttemptWindowMinutes") != std::wstring::npos) == limited &&
              (command.find(L"-LockoutMinutes") != std::wstring::npos) == limited,
            "creation arguments did not match the selected lockout mode");
    }

    for (const bool previouslyEncrypted : {false, true}) {
        PasswordDialogState plain{true};
        plain.notify = CapturePasswordWarning;
        const HWND blank = CreateDialogParamW(g_instance, MAKEINTRESOURCEW(VaultPasswordDialogResource(true)), parent,
            PasswordDialogProcedure, reinterpret_cast<LPARAM>(&plain));
        Check(blank != nullptr, "blank-password creation dialog did not load");
        if (previouslyEncrypted) {
            SetDlgItemTextW(blank, IDC_VAULT_PASSWORD, L"Sample vault password");
            SetDlgItemTextW(blank, IDC_VAULT_MAX_ATTEMPTS, L"3");
            SetDlgItemTextW(blank, IDC_VAULT_ATTEMPT_WINDOW, L"10");
            SetDlgItemTextW(blank, IDC_VAULT_LOCKOUT_MINUTES, L"5");
            SetDlgItemTextW(blank, IDC_VAULT_PASSWORD, L"");
        }
        for (const int id : {IDC_VAULT_MAX_ATTEMPTS, IDC_VAULT_ATTEMPT_WINDOW, IDC_VAULT_LOCKOUT_MINUTES})
            Check(IsWindowEnabled(GetDlgItem(blank, id)), "password lockout settings should remain available for creation");
        passwordWarningCount = 0;
        SendMessageW(blank, WM_COMMAND, IDOK, 0);
        Check(!plain.legacyNoPassword && plain.password.empty() && passwordWarningCount == 1 &&
            passwordWarning.find(L"12") != std::wstring::npos && IsWindow(blank),
            "blank creation was accepted or did not explain the password requirement");
        DestroyWindow(blank);
    }
    ClearVaultPassword();

    PasswordDialogState unlock{};
    const HWND dialog = CreateDialogParamW(g_instance, MAKEINTRESOURCEW(VaultPasswordDialogResource(false)), parent,
        PasswordDialogProcedure, reinterpret_cast<LPARAM>(&unlock));
    Check(dialog && GetDlgItem(dialog, IDC_VAULT_PASSWORD) && !GetDlgItem(dialog, IDC_VAULT_MAX_ATTEMPTS) &&
          !GetDlgItem(dialog, IDC_VAULT_ATTEMPT_WINDOW) &&
          !GetDlgItem(dialog, IDC_VAULT_LOCKOUT_MINUTES), "unlock dialog did not load its password-only layout");
    SendMessageW(dialog, WM_COMMAND, IDOK, 0);
    Check(unlock.legacyNoPassword && unlock.password.empty(), "existing unencrypted vaults lost blank-password access");
    g_legacyNoPassword = unlock.legacyNoPassword;
    Check(PasswordLineInput() == "\n", "legacy access did not send an explicit blank password line");
    ClearVaultPassword();
    DestroyWindow(dialog);
}

int tripwireWarningAnswer = IDNO;
int tripwireWarnings{};
int WINAPI CaptureTripwireWarning(HWND, LPCWSTR text, LPCWSTR, UINT flags) {
    ++tripwireWarnings;
    const std::wstring warning(text);
    Check((flags & MB_TYPEMASK) == MB_YESNO && (flags & MB_DEFMASK) == MB_DEFBUTTON2 &&
          (flags & MB_ICONMASK) == MB_ICONWARNING, "destructive creation warning must default to No");
    for (const auto* phrase : {L"ALL contents", L"Previewing/editing", L"exporting a copy", L"exporting the whole vault", L"no further confirmation"})
        Check(warning.find(phrase) != std::wstring::npos, "creation warning omitted a destructive consequence or trigger");
    return tripwireWarningAnswer;
}
bool CaptureTripwireConfirmation(HWND owner) { return ConfirmDestructiveTripwire(owner, CaptureTripwireWarning); }

void TestVaultTripwireActions(HWND parent) {
    RECT importBounds{}, baitBounds{};
    GetWindowRect(GetDlgItem(g_pages[0], ID_IMPORT), &importBounds);
    Check(GetWindowRect(GetDlgItem(g_pages[0], ID_CREATE_TRIPWIRE), &baitBounds) &&
          baitBounds.top == importBounds.top && baitBounds.left >= importBounds.right,
        "the tripwire button is not beside Import file");
    TaskResult trigger;
    trigger.directSource = true;
    trigger.exitCode = 72;
    trigger.output = "Other diagnostic\r\nNTH_TRIPWIRE_ERASE\r\n";
    Check(TripwireTriggered(trigger), "valid tripwire event was ignored");
    trigger.exitCode = 1;
    Check(!TripwireTriggered(trigger), "generic failure was accepted as a tripwire event");
    trigger.exitCode = 72;
    trigger.directSource = false;
    Check(!TripwireTriggered(trigger), "an unrelated process supplied a destructive event");
    trigger.directSource = true;
    for (const auto* invalid : {"NTH_TRIPWIRE_LOCK 5\n", "path=/NTH_TRIPWIRE_ERASE\n", "NTH_TRIPWIRE_ERASE extra\n"}) {
        trigger.output = invalid;
        Check(!TripwireTriggered(trigger), "a legacy or partial marker requested destruction");
    }
    const auto command = WorkflowCommand(L"TripwireErase", L"1", L"64", L"ATA-FIXTURE", {}, {}, std::wstring(64, L'A'));
    Check(command.find(L"TripwireErase") != std::wstring::npos && command.find(L"-TripwireTarget") != std::wstring::npos &&
          command.find(L"-Confirmed") != std::wstring::npos && command.find(L"-PasswordStdin") != std::wstring::npos &&
          command.find(L"-TripwireMinutes") == std::wstring::npos,
        "the destructive workflow did not pin its target, authenticate recovery or remove the timer");
    TaskResult pending;
    pending.exitCode = 1; pending.display = L"Disk workflow: Open";
    pending.output = "NTH_TRIPWIRE_ERASE_PENDING\nNTH_VAULT_SIZE_MIB 64\nNTH_SESSION_TARGET " + std::string(64, 'A') + "\n";
    g_guided = {GuidedFlow::OpenHidden, 1, L"3", L"ATA-FIXTURE", L""};
    Check(CapturePendingTripwire(pending, Utf8ToWide(pending.output)) && !g_direct && g_tripwireErasePending &&
          g_directDisk == L"3" && g_directSize == L"64" && g_tripwireEraseTarget == std::wstring(64, L'A'),
          "a fresh installation did not capture the disk-marked recovery target without opening files");
    Check(CloseNeedsPassword(), "unfinished erasure did not require authentication");
    pending.output += "NTH_TRIPWIRE_ERASED\n";
    Check(CapturePendingTripwire(pending, Utf8ToWide(pending.output)) && !CloseNeedsPassword(),
          "Close prompted for a password after verified erasure");
    const auto retry = WorkflowCommand(L"TripwireErase", g_directDisk, g_directSize, g_directSerial,
        {}, {}, g_tripwireEraseTarget, {}, false);
    Check(retry.find(L"-PasswordStdin") == std::wstring::npos && retry.find(L"-WaitForReconnect") != std::wstring::npos,
          "verified erasure retry requested credentials or skipped reconnect handling");
    pending.display = kOpenText;
    Check(!CapturePendingTripwire(pending, Utf8ToWide(pending.output)), "file output supplied a pending recovery target");
    g_tripwireErasePending = g_tripwireEraseVerified = g_closePending = false;
    g_tripwireEraseTarget.clear(); ResetGuided();
    const bool oldDirect = g_direct;
    struct Unavailable { bool direct, unencrypted, closing, stale, busy; };
    for (const auto state : {Unavailable{false,false,false,false,false}, Unavailable{true,true,false,false,false},
            Unavailable{true,false,true,false,false}, Unavailable{true,false,false,true,false}, Unavailable{true,false,false,false,true}}) {
        g_direct=state.direct; g_legacyNoPassword=state.unencrypted; g_closePending=state.closing;
        g_sessionStale=state.stale; g_busy=state.busy;
        RefreshControlAvailability();
        Check(!IsActionAvailable(ID_CREATE_TRIPWIRE) && !IsWindowEnabled(GetDlgItem(g_pages[0], ID_CREATE_TRIPWIRE)),
            "tripwire button enabled without a usable encrypted vault");
        tripwireWarnings=0; renameArguments.clear();
        HandleCommand(parent, ID_CREATE_TRIPWIRE, CaptureRename, CaptureReplacement, CaptureImportFile, CaptureTripwireConfirmation);
        Check(tripwireWarnings == 0 && renameArguments.empty(), "disabled tripwire action opened a dialog or created a file");
    }
    g_busy=g_closePending=g_sessionStale=false;
    g_direct = true; g_legacyNoPassword = false; g_currentTab = 0;
    RefreshControlAvailability();
    Check(IsWindowEnabled(GetDlgItem(g_pages[0], ID_CREATE_TRIPWIRE)), "tripwire button disabled in an open encrypted vault");
    PopulateVaultList(L"DIR 0 /destination\n");
    SelectVaultRow(0);
    importFileSelection.reset(); importPickerCalls = 0;
    for (const int answer : {IDNO, IDYES}) {
        tripwireWarningAnswer = answer; tripwireWarnings = 0; renameArguments.clear();
        HandleCommand(parent, ID_CREATE_TRIPWIRE, CaptureRename, CaptureReplacement, CaptureImportFile, CaptureTripwireConfirmation);
        Check(tripwireWarnings == 1, "creation did not present the destructive warning");
        Check(answer == IDNO ? renameArguments.empty() :
            renameArguments == std::vector<std::wstring>{L"create-erase-tripwire", L"/destination/Tripwire.txt"},
            "declining created bait, or accepting did not create destructive bait in the selected directory");
        Check(importPickerCalls == 0, "generated tripwire creation opened an import picker");
    }
    PopulateVaultList(L"DIR 0 /destination\nFILE 1 /destination/Tripwire.txt\nDIR 0 /destination/Tripwire (2).txt\n"
                      L"FILE 1 /destination/Tripwire (4).txt\nFILE 1 /Tripwire.txt\n");
    SelectVaultRow(0);
    Check(NewVaultTripwirePath() == L"/destination/Tripwire (3).txt", "generated naming collided with an existing file/folder");
    HandleCommand(parent, ID_CREATE_TRIPWIRE, CaptureRename, CaptureReplacement, CaptureImportFile, CaptureTripwireConfirmation);
    Check(renameArguments == std::vector<std::wstring>{L"create-erase-tripwire", L"/destination/Tripwire (3).txt"},
          "generated creation did not use the collision-free destination");
    SelectVaultRow(-1);
    Check(NewVaultTripwirePath() == L"/Tripwire (2).txt", "generated naming did not use the root when nothing was selected");
    g_tripwireErasePending = true; g_tripwireEraseVerified = true; g_closePending = true; g_direct = false;
    Check(!IsActionAvailable(ID_OPEN_HIDDEN) && !IsActionAvailable(ID_CREATE_TRIPWIRE) && IsActionAvailable(ID_SAVE_AND_HIDE),
        "pending erasure allowed reopening/creation or disabled recovery");
    g_guided = {GuidedFlow::TripwireErase, 1, L"1", L"ATA-FIXTURE", L"64"};
    ContinueGuided(parent);
    Check(!g_direct && !g_tripwireErasePending && !g_tripwireEraseVerified && !g_closePending && g_tripwireEraseTarget.empty() &&
          GetText(g_status).find(L"erased and verified") != std::wstring::npos,
          "successful tripwire erasure retained a session or reported only concealment");
    g_direct = oldDirect;
    ClearVaultUi();
}

void TestTextEditor(HWND parent) {
    TextDocument document;
    document.path = L"/folder/notes.txt";
    const std::string original = "\xef\xbb\xbf" "caf\xc3\xa9\nline 2\r\nlast";
    Check(document.Load("ATA diagnostics\nNTH_EDIT_TEXT 42 " + std::to_string(original.size()) + "\n" + original),
          "editor could not decode a verified file");
    Check(document.text == L"caf\u00e9\r\nline 2\r\nlast" && document.crc == L"42", "editor decoded the wrong text");
    nthmem::String encoded;
    nthmem::WideString edited(document.text);
    edited += L"!";
    Check(document.Encode(edited, encoded) && encoded.view() == original + "!", "save lost BOM, Unicode or line endings");
    TextDocument empty, legacy, truncated;
    Check(empty.Load("\nNTH_EDIT_TEXT 0 0\n") && empty.Encode(L"", encoded) && encoded.empty(), "empty file round trip failed");
    Check(legacy.Load("\nNTH_EDIT_TEXT 1 1\n\xff") && legacy.readOnly && !legacy.Encode(L"x", encoded), "legacy text was editable");
    Check(!truncated.Load("\nNTH_EDIT_TEXT 1 3\nab"), "truncated editor response accepted");

    HWND editor = CreateDialogParamW(g_instance, MAKEINTRESOURCEW(IDD_TEXT_EDITOR), parent,
                                     TextEditorProcedure, reinterpret_cast<LPARAM>(&document));
    Check(editor != nullptr, "editor dialog creation failed");
    const HWND body = GetDlgItem(editor, IDC_TEXT_BODY);
    Check(GetText(body) == L"caf\u00e9\r\nline 2\r\nlast" && document.text.empty() &&
        !IsWindowEnabled(GetDlgItem(editor, IDOK)), "editor loaded incorrect contents or retained its redundant plaintext copy");
    g_direct = true;
    SendMessageW(body, EM_SETSEL, GetWindowTextLengthW(body), GetWindowTextLengthW(body));
    SendMessageW(body, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"!"));
    Check(IsWindowEnabled(GetDlgItem(editor, IDOK)) && GetText(body) == L"caf\u00e9\r\nline 2\r\nlast!", "typing did not enable Save");
    const auto handle = reinterpret_cast<HLOCAL>(SendMessageW(body, EM_GETHANDLE, 0, 0));
    expectedWipedAddress = LocalLock(handle);
    Check(expectedWipedAddress != nullptr, "editor text buffer is unavailable for cleanup");
    LocalUnlock(handle);
    expectedAddressWiped = false;
    wipeContainedNonzero = false;
    nthmem::onWipedAllocation = ObserveWipedAllocation;
    g_direct = false;
    DestroyWindow(editor);
    nthmem::onWipedAllocation = nullptr;
    Check(expectedAddressWiped && !wipeContainedNonzero, "closing the editor did not overwrite its detached text buffer");
    expectedWipedAddress = nullptr;
    g_textEditor = nullptr;
}

void TestWindowLayout(HWND parent) {
    const auto bounds = [](HWND control) {
        RECT rect{};
        GetWindowRect(control, &rect);
        MapWindowPoints(nullptr, GetParent(control), reinterpret_cast<POINT*>(&rect), 2);
        return rect;
    };
    RECT original{};
    GetWindowRect(parent, &original);
    const auto resize = [&](int width, int height) {
        RECT outer{0, 0, width, height};
        AdjustWindowRectEx(&outer, static_cast<DWORD>(GetWindowLongPtrW(parent, GWL_STYLE)), FALSE, 0);
        SetWindowPos(parent, nullptr, 0, 0, outer.right - outer.left, outer.bottom - outer.top,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    };
    for (const auto size : {POINT{kMinimumClientWidth, kMinimumClientHeight},
                            POINT{1600, 1000}, POINT{1920, 1080}}) {
        resize(size.x, size.y);
        const auto list = bounds(g_vaultList);
        const auto import = bounds(GetDlgItem(g_pages[0], ID_IMPORT));
        const auto edit = bounds(GetDlgItem(g_pages[0], ID_PREVIEW_TEXT));
        const auto output = bounds(g_output);
        Check(list.right < edit.left && list.top == import.top && list.bottom >= edit.bottom,
            "resized file controls overlap or extend below the list");
        Check(import.bottom - import.top >= 36 && output.bottom - output.top >= 21,
            "compact layout makes actions or console too small");
        for (HWND container : {parent, g_pages[0], g_pages[1]}) {
            RECT client{};
            GetClientRect(container, &client);
            for (HWND child = GetWindow(container, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
                const auto rect = bounds(child);
                Check(rect.left >= 0 && rect.top >= 0 && rect.right <= client.right && rect.bottom <= client.bottom,
                    "resizing clipped a control outside its parent");
            }
        }
    }
    MINMAXINFO limits{};
    SendMessageW(parent, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
    Check(limits.ptMinTrackSize.x >= kMinimumClientWidth && limits.ptMinTrackSize.y >= kMinimumClientHeight,
        "window minimum size is missing");

    // Exercise the real message dispatcher with keyboard focus in a child.
    resize(kMinimumClientWidth, kMinimumClientHeight);
    const auto style = GetWindowLongPtrW(parent, GWL_STYLE);
    WINDOWPLACEMENT before{sizeof(before)};
    GetWindowPlacement(parent, &before);
    MSG key{};
    key.hwnd = g_output;
    key.message = WM_KEYDOWN;
    key.wParam = VK_F11;
    DispatchGuiMessage(key);
    Check(g_fullscreen && !(GetWindowLongPtrW(parent, GWL_STYLE) & WS_OVERLAPPEDWINDOW),
        "F11 from a focused child did not enter fullscreen");
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(parent, MONITOR_DEFAULTTONEAREST), &monitor);
    RECT fullscreen{};
    GetWindowRect(parent, &fullscreen);
    Check(EqualRect(&fullscreen, &monitor.rcMonitor), "fullscreen did not cover the monitor");
    key.lParam = 1LL << 30;
    DispatchGuiMessage(key);
    Check(g_fullscreen, "holding F11 repeatedly toggled fullscreen");
    key.lParam = 0;
    key.wParam = VK_ESCAPE;
    DispatchGuiMessage(key);
    WINDOWPLACEMENT after{sizeof(after)};
    GetWindowPlacement(parent, &after);
    Check(!g_fullscreen && (GetWindowLongPtrW(parent, GWL_STYLE) & ~WS_VISIBLE) == (style & ~WS_VISIBLE) &&
        EqualRect(&before.rcNormalPosition, &after.rcNormalPosition),
        "Escape did not restore the window's style and placement");
    ShowWindow(parent, SW_MAXIMIZE);
    ToggleFullscreen(parent);
    ToggleFullscreen(parent);
    Check(IsZoomed(parent), "leaving fullscreen lost the maximized state");
    ShowWindow(parent, SW_RESTORE);
    ShowWindow(parent, SW_HIDE);
    SetWindowPos(parent, nullptr, original.left, original.top, original.right - original.left,
        original.bottom - original.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

void CheckVaultButtons(bool prepare, bool open, bool close, bool files) {
    const auto enabled = [](int id) { return IsWindowEnabled(GetDlgItem(g_pages[0], id)) != FALSE; };
    Check(enabled(ID_NEW_VAULT) == prepare, "Prepare button does not match session state");
    Check(enabled(ID_OPEN_HIDDEN) == open, "Open button does not match session state");
    Check(enabled(ID_SAVE_AND_HIDE) == close, "Close button does not match session state");
    for (int id : {ID_VERIFY_VAULT, ID_PREVIEW_TEXT, ID_MKDIR, ID_IMPORT,
                   ID_EXPORT, ID_EXPORT_ZIP, ID_RENAME, ID_DELETE})
        Check(enabled(id) == files, "file action button does not match session state");
    Check(enabled(ID_CREATE_TRIPWIRE) == (files && !g_legacyNoPassword && !g_tripwireErasePending),
        "tripwire button does not match encrypted session availability");
}

int closeNoticeCount{};
std::wstring closeNotice;
int WINAPI CaptureCloseNotice(HWND, LPCWSTR text, LPCWSTR, UINT flags) {
    ++closeNoticeCount;
    closeNotice = text;
    Check((flags & MB_TYPEMASK) == MB_OK, "close warning offers an exit bypass");
    return IDOK;
}

void TestExitGuard(HWND parent) {
    struct State { bool busy, direct, pending, stale, reconnect; };
    for (const auto state : {State{true, false, false, false, false},
                            State{true, true, false, false, false},
                            State{false, true, false, false, false},
                            State{false, false, true, false, false},
                            State{false, false, false, true, false},
                            State{false, false, true, false, true}}) {
        g_busy = state.busy;
        g_direct = state.direct;
        g_closePending = state.pending;
        g_sessionStale = state.stale;
        g_reconnectPending = state.reconnect;
        closeNoticeCount = 0;
        for (int attempt = 0; attempt < 2; ++attempt) RequestAppClose(parent, CaptureCloseNotice);
        Check(IsWindow(parent) && IsWindow(g_vaultList) && closeNoticeCount == 2,
            "acknowledging the close warning allowed an unsafe exit");
        Check(closeNotice.find(state.busy ? L"Wait for the current operation" : L"Close & hide vault") != std::wstring::npos,
            "close warning does not explain the next step");
        Check(g_busy == state.busy && g_direct == state.direct && g_closePending == state.pending &&
            g_sessionStale == state.stale && g_reconnectPending == state.reconnect,
            "blocked close changed the disk session state");
    }
    g_busy = g_direct = g_closePending = g_sessionStale = g_reconnectPending = false;
}

int main() {
    g_instance = GetModuleHandleW(nullptr);
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&common);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = WindowProcedure;
    windowClass.hInstance = g_instance;
    windowClass.lpszClassName = L"NothingThereVaultSessionTest";
    RegisterClassW(&windowClass);
    HWND parent = CreateWindowExW(0, windowClass.lpszClassName, L"Vault session test", WS_OVERLAPPEDWINDOW,
        0, 0, 1235, 985, nullptr, nullptr, g_instance, nullptr);
    try {
        Check(parent != nullptr, "hidden test window creation failed");
        TestConsoleCopy();
        TestSensitiveBuffers();
        CheckVaultButtons(true, true, false, false);
        TestExitGuard(parent);
        TestWindowLayout(parent);
        TestIdleSessionRecovery();
        TestVaultPasswordDialogs(parent);
        TestVaultTripwireActions(parent);
        std::cout << "VAULT TRIPWIRE ACTION TESTS PASSED - encrypted-session gating, confirmation, generation and recovery\n";
        std::cout << "VAULT PASSWORD DIALOG TESTS PASSED - visible creation fields, blank and configured settings, password cleanup and unlock layout\n";
        TestTextEditor(parent);
        std::cout << "PLAINTEXT BUFFER CLEANUP TESTS PASSED - allocations zeroed before release, growth, short strings, shortened tails, task lifetimes, stack buffers and native editor destruction\n";
        TestDiskDropdown(parent);
        TestDestroyDetection(parent);
        Check(g_size && IsWindowEnabled(g_size), "creation size should initially be editable");
        TaskResult opened;
        opened.exitCode = 0;
        opened.display = L"Disk workflow: Open";

        for (const auto* initial : {L"", L"64", L"512"}) {
            g_guided = {GuidedFlow::OpenHidden, 1, L"1", L"ATA-FIXTURE", L""};
            SetText(g_size, initial);
            SetBusy(true, L"Opening");
            CheckVaultButtons(false, false, false, false);
            Check(!IsWindowEnabled(g_size), "size editable during detection");
            Check(CaptureOpenVaultSize(opened, L"VERIFY PASS\r\nNTH_VAULT_SIZE_MIB 150\r\n"),
                "verified size was not captured");
            Check(GetText(g_size) == L"150" && g_guided.size == L"150", "detected size did not replace the creation value");
            SetDirectMode(true);
            SetBusy(false, L"Opened");
            CheckVaultButtons(false, false, true, true);
            Check(g_directSize == L"150", "file operations are not pinned to detected bounds");
            Check(!IsWindowEnabled(g_size), "size unlocked after opening");
            SetBusy(true, L"Editing");
            SetBusy(false, L"Edited");
            CheckVaultButtons(false, false, true, true);
            Check(!IsWindowEnabled(g_size), "file operation completion unlocked size");

            // A failed concealment must retain the size lock for a retry.
            g_guided = {GuidedFlow::SaveAndHide, 1, L"1", L"ATA-FIXTURE", L"150"};
            g_closePending = true;
            SetDirectMode(false);
            SetBusy(false, L"Close incomplete");
            CheckVaultButtons(false, false, true, false);
            Check(!IsWindowEnabled(g_size), "failed Close unlocked size");
            HandleCommand(parent, ID_OPEN_HIDDEN); // Even a synthetic click must be ignored.
            Check(g_guided.flow == GuidedFlow::SaveAndHide, "pending Close allowed a new Open workflow");
            g_guided = {GuidedFlow::SaveAndHide, 1, L"1", L"ATA-FIXTURE", L"150"};
            ContinueGuided(parent); // Successful Close finalization; no backend.
            CheckVaultButtons(true, true, false, false);
            Check(IsWindowEnabled(g_size) && !g_direct && !g_closePending, "successful Close did not unlock size");
            SetText(g_size, L"256");
            Check(GetText(g_size) == L"256", "creation size is not editable after closing");
        }

        for (const auto* invalid : {L"", L"NTH_VAULT_SIZE_MIB 0\n", L"NTH_VAULT_SIZE_MIB 131072\n",
                L"NTH_VAULT_SIZE_MIB 150MB\n", L"NTH_VAULT_SIZE_MIB 1.5\n", L"NTH_VAULT_SIZE_MIB -1\n",
                L"NTH_VAULT_SIZE_MIB 999999999999999999999\n", L"NTH_VAULT_SIZE_MIB 150\nNTH_VAULT_SIZE_MIB 150\n"}) {
            g_guided = {GuidedFlow::OpenHidden, 1, L"1", L"ATA-FIXTURE", L"512"};
            SetText(g_size, L"512");
            Check(!CaptureOpenVaultSize(opened, invalid), "ambiguous/invalid size accepted");
            Check(g_guided.size == L"512" && GetText(g_size) == L"512", "invalid result changed session bounds");
        }
        const auto* marker = L"NTH_VAULT_SIZE_MIB 150\n";
        TaskResult recovery;
        recovery.exitCode = 1;
        recovery.display = L"Disk workflow: Open";
        recovery.output = "NTH_OPEN_RECOVERY_REQUIRED\nNTH_VAULT_SIZE_MIB 150\n";
        g_guided = {GuidedFlow::OpenHidden, 1, L"6", L"ATA-FIXTURE", L""};
        Check(CaptureFailedOpenRecovery(recovery, Utf8ToWide(recovery.output)), "failed Open did not capture recovery state");
        CheckVaultButtons(false, false, true, false);
        Check(g_directDisk == L"6" && g_directSize == L"150" && !g_direct, "Open recovery lost its target or claimed an open vault");
        recovery.output = "NTH_OPEN_RESTORED\nNTH_OPEN_RESTORED_ONLINE\n";
        Check(CaptureFailedOpenRecovery(recovery, Utf8ToWide(recovery.output)), "restored Open did not clear recovery state");
        CheckVaultButtons(true, true, false, false);
        Check(GetText(g_locationLabel).find(L"normal volume online") != std::wstring::npos, "restored Open retained an offline warning");
        recovery.display = L"View concealed text file /notes.txt";
        Check(!CaptureFailedOpenRecovery(recovery, Utf8ToWide(recovery.output)), "file content changed Open recovery state");
        ResetGuided();
        TaskResult failed = opened;
        failed.exitCode = 1;
        Check(!CaptureOpenVaultSize(failed, marker), "failed workflow changed size");
        TaskResult preview = opened;
        preview.display = L"View concealed text file /documents/test.txt";
        Check(!CaptureOpenVaultSize(preview, marker), "file preview changed size");
        g_guided.stage = 2;
        Check(!CaptureOpenVaultSize(opened, marker), "list/verification stage changed session bounds");

        const std::wstring workflowOutput = L"VERIFY PASS\r\nNTH_VAULT_SIZE_MIB 150\r\nNTH_VAULT_DESTROYED\nDone";
        Check(FormatConsoleOutput(opened, workflowOutput) ==
            L"Vault verified.\r\nHPA size: 150 MiB\r\nVault erased\nDone", "console protocol labels were not formatted");
        Check(workflowOutput.find(L"NTH_VAULT_SIZE_MIB") != std::wstring::npos, "console formatting modified protocol data");
        const std::wstring userText = L"vault\r\nNTH_VAULT_SIZE_MIB 150\nNTH_VAULT_DESTROYED";
        Check(FormatConsoleOutput(preview, userText) == userText, "console wording changed a user's text preview");
        Check(FormatConsoleOutput(opened, L"Stored /vault/NTH_VAULT_DESTROYED.txt\n") ==
            L"Stored /vault/NTH_VAULT_DESTROYED.txt\n", "console wording changed a user path");
        TaskResult zipExport = opened;
        zipExport.display = L"Export all HPA files as private 7z";
        Check(!HasWorkflowMarker(zipExport, L"Saved 7z: C:\\NTH_VAULT_DESTROYED.7z\n", L"NTH_VAULT_DESTROYED"),
            "ZIP destination retargeted session state");
        Check(!HasWorkflowMarker(preview, L"NTH_VAULT_DESTROYED\n", L"NTH_VAULT_DESTROYED"),
            "preview content supplied a workflow marker");
        Check(HasWorkflowMarker(opened, L"NTH_VAULT_DESTROYED\r\n", L"NTH_VAULT_DESTROYED"),
            "real workflow marker was not accepted");
        Check(!HasWorkflowMarker(opened, L"Verification failed for /NTH_VAULT_DESTROYED\n", L"NTH_VAULT_DESTROYED"),
            "workflow diagnostic path supplied a marker");

        TaskResult importRefused;
        importRefused.display = L"Import file to /secret/test.txt";
        importRefused.directSource = true;
        importRefused.exitCode = 2;
        const std::wstring invalidSession = L"NTH_DIRECT_SESSION_INVALID\r\nREFUSED: HPA storage is concealed again.\r\n";
        Check(DirectSessionWasLost(importRefused, invalidSession), "refused direct source left the session active");
        TaskResult zipRefused = importRefused;
        zipRefused.display = L"Export all HPA files as private 7z";
        zipRefused.exitCode = 1;
        Check(DirectSessionWasLost(zipRefused, invalidSession), "ZIP wrapper lost source invalidation");
        TaskResult successfulPreview = preview;
        successfulPreview.directSource = true;
        Check(!DirectSessionWasLost(successfulPreview, invalidSession), "preview text invalidated the session");
        Check(FormatConsoleOutput(successfulPreview, invalidSession) == invalidSession, "preview content was rewritten as a failure");
        TaskResult operationFailure = importRefused;
        operationFailure.exitCode = 3;
        Check(!DirectSessionWasLost(operationFailure, L"Parent directory missing\n"), "ordinary operation error ended the session");
        Check(!DirectSessionWasLost(operationFailure, L"Import /NTH_DIRECT_SESSION_INVALID/file.txt\n"), "user path supplied a session marker");
        Check(FormatConsoleOutput(importRefused, invalidSession).find(L"NTH_DIRECT_SESSION_INVALID") == std::wstring::npos,
            "internal session marker leaked into console text");
        TaskResult interruptedImport = importRefused;
        interruptedImport.exitCode = 3; interruptedImport.refreshVault = true;
        const std::wstring interruptedOutput = L"NTH_STORE_REOPEN_REQUIRED\r\nStorage write interrupted.\n";
        Check(StoreWriteNeedsReopen(interruptedImport, interruptedOutput), "interrupted mutation did not require reopening");
        Check(!StoreWriteNeedsReopen(interruptedImport, L"Import /NTH_STORE_REOPEN_REQUIRED/file.txt\n"),
            "user path forged an interrupted-write marker");
        Check(!StoreWriteNeedsReopen(successfulPreview, interruptedOutput), "preview content required reopening");
        interruptedImport.exitCode = 0;
        Check(!StoreWriteNeedsReopen(interruptedImport, interruptedOutput), "successful operation required reopening");
        interruptedImport.exitCode = 3;
        Check(FormatConsoleOutput(interruptedImport, interruptedOutput).find(L"NTH_STORE_REOPEN_REQUIRED") == std::wstring::npos,
            "internal interrupted-write marker leaked into console text");

        g_guided = {GuidedFlow::OpenHidden, 1, L"1", L"ATA-FIXTURE", L"150"};
        SetDirectMode(true);
        PopulateExpandedVaultList(L"FILE 1 /secret/test.txt\n");
        SelectVaultRow(0);
        g_selectionAfterRefresh = L"/secret/test.txt";
        EndStaleDirectSession(true);
        Check(GetText(g_status).find(L"changes were saved") != std::wstring::npos &&
            GetText(g_locationLabel).find(L"still be exposed") != std::wstring::npos,
            "interrupted write did not explain uncertain commit and exposure");
        Check(!g_direct && g_sessionStale, "failed source kept claiming direct editing");
        Check(SelectedVaultPath().empty() && g_selectionAfterRefresh.empty() &&
            ListView_GetItemCount(g_vaultList) == 0, "stale file UI was retained");
        Check(IsWindowEnabled(g_disk) && !IsWindowEnabled(g_size), "stale session did not allow number correction while pinning size");
        CheckVaultButtons(false, true, true, false);
        Check(g_directSerial == L"ATA-FIXTURE" && g_directSize == L"150", "stale session lost pinned target identity");
        SetBusy(true, L"Reopening");
        SetBusy(false, L"Retry");
        CheckVaultButtons(false, true, true, false);
        Check(!IsWindowEnabled(g_size), "busy completion unlocked a stale session size");
        g_guided = {GuidedFlow::OpenHidden, 1, L"6", L"ATA-FIXTURE", L""};
        Check(CaptureOpenVaultSize(opened, L"NTH_VAULT_SIZE_MIB 150\n"), "reopen lost size detection");
        SetDirectMode(true);
        Check(g_direct && !g_sessionStale && g_directDisk == L"6", "verified reopen did not replace stale session");
        Check(!IsWindowEnabled(g_size), "verified reopened session did not retain size lock");
        TestFileDrops();
        TestInlineRename(parent);
        TestVaultMoves(parent);
        EndStaleDirectSession();
        g_guided = {GuidedFlow::SaveAndHide, 1, L"6", L"ATA-FIXTURE", L"150"};
        ContinueGuided(parent);
        Check(!g_sessionStale && IsWindowEnabled(g_size), "verified concealment did not clear stale lock");

        SendMessageW(parent, WM_CLOSE, 0, 0);
        Check(!IsWindow(parent), "verified concealment did not permit normal app closure");
        std::cout << "ALL GUI VAULT SESSION TESTS PASSED - disk dropdown, detection, locking, stale source/reopen, Close retry, output isolation, selection-based creation/import and actions, file drops, inline rename, internal moves and expandable folder hierarchy\n";
        return 0;
    } catch (const std::exception& error) {
        if (parent) DestroyWindow(parent);
        std::cerr << error.what() << "\n";
        return 1;
    }
}
