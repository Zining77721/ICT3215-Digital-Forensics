// Exercise the real GUI state transitions using hidden controls. No button is
// clicked, no subprocess is launched, and no physical disk API is called.
#include "../src/nothingthere_gui.cpp"
#include <iostream>
#include <stdexcept>

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

int main() {
    g_instance = GetModuleHandleW(nullptr);
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&common);
    HWND parent = CreateWindowExW(0, L"STATIC", L"Vault session test", 0,
        0, 0, 1235, 985, nullptr, nullptr, g_instance, nullptr);
    try {
        Check(parent != nullptr, "hidden test window creation failed");
        CreateTaskInterface(parent);
        Check(g_size && IsWindowEnabled(g_size), "creation size should initially be editable");
        TaskResult opened;
        opened.exitCode = 0;
        opened.display = L"Disk workflow: Open";

        for (const auto* initial : {L"", L"64", L"512"}) {
            g_guided = {GuidedFlow::OpenHidden, 1, L"1", L"ATA-FIXTURE", L""};
            SetText(g_size, initial);
            SetBusy(true, L"Opening");
            Check(!IsWindowEnabled(g_size), "size editable during detection");
            Check(CaptureOpenVaultSize(opened, L"VERIFY PASS\r\nNTH_VAULT_SIZE_MIB 150\r\n"),
                "verified size was not captured");
            Check(GetText(g_size) == L"150" && g_guided.size == L"150", "detected size did not replace the creation value");
            SetDirectMode(true);
            SetBusy(false, L"Opened");
            Check(g_directSize == L"150", "file operations are not pinned to detected bounds");
            Check(!IsWindowEnabled(g_size), "size unlocked after opening");
            SetBusy(true, L"Editing");
            SetBusy(false, L"Edited");
            Check(!IsWindowEnabled(g_size), "file operation completion unlocked size");

            // A failed concealment must retain the size lock for a retry.
            g_closePending = true;
            SetDirectMode(false);
            SetBusy(false, L"Close incomplete");
            Check(!IsWindowEnabled(g_size), "failed Close unlocked size");
            g_guided = {GuidedFlow::SaveAndHide, 1, L"1", L"ATA-FIXTURE", L"150"};
            ContinueGuided(parent); // Successful Close finalization; no backend.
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
            L"VERIFY PASS\r\nHPA size: 150 MiB\r\nHPA storage erased\nDone", "console protocol labels were not formatted");
        Check(workflowOutput.find(L"NTH_VAULT_SIZE_MIB") != std::wstring::npos, "console formatting modified protocol data");
        const std::wstring userText = L"vault\r\nNTH_VAULT_SIZE_MIB 150\nNTH_VAULT_DESTROYED";
        Check(FormatConsoleOutput(preview, userText) == userText, "console wording changed a user's text preview");
        Check(FormatConsoleOutput(opened, L"Stored /vault/NTH_VAULT_DESTROYED.txt\n") ==
            L"Stored /vault/NTH_VAULT_DESTROYED.txt\n", "console wording changed a user path");
        TaskResult zipExport = opened;
        zipExport.display = L"Export all HPA files as ZIP";
        Check(!HasWorkflowMarker(zipExport, L"Saved ZIP: C:\\NTH_VAULT_DESTROYED.zip\n", L"NTH_VAULT_DESTROYED"),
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
        zipRefused.display = L"Export all HPA files as ZIP";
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

        g_guided = {GuidedFlow::OpenHidden, 1, L"1", L"ATA-FIXTURE", L"150"};
        SetDirectMode(true);
        SetText(g_vaultPath, L"/secret/test.txt");
        EndStaleDirectSession();
        Check(!g_direct && g_sessionStale, "failed source kept claiming direct editing");
        Check(GetText(g_vaultPath).empty() && ListView_GetItemCount(g_vaultList) == 0, "stale file UI was retained");
        Check(IsWindowEnabled(g_disk) && !IsWindowEnabled(g_size), "stale session did not allow number correction while pinning size");
        Check(g_directSerial == L"ATA-FIXTURE" && g_directSize == L"150", "stale session lost pinned target identity");
        SetBusy(true, L"Reopening");
        SetBusy(false, L"Retry");
        Check(!IsWindowEnabled(g_size), "busy completion unlocked a stale session size");
        g_guided = {GuidedFlow::OpenHidden, 1, L"6", L"ATA-FIXTURE", L""};
        Check(CaptureOpenVaultSize(opened, L"NTH_VAULT_SIZE_MIB 150\n"), "reopen lost size detection");
        SetDirectMode(true);
        Check(g_direct && !g_sessionStale && g_directDisk == L"6", "verified reopen did not replace stale session");
        Check(!IsWindowEnabled(g_size), "verified reopened session did not retain size lock");
        EndStaleDirectSession();
        g_guided = {GuidedFlow::SaveAndHide, 1, L"6", L"ATA-FIXTURE", L"150"};
        ContinueGuided(parent);
        Check(!g_sessionStale && IsWindowEnabled(g_size), "verified concealment did not clear stale lock");

        DestroyWindow(parent);
        std::cout << "ALL GUI VAULT SESSION TESTS PASSED - detection, locking, stale source/reopen, Close retry and output isolation\n";
        return 0;
    } catch (const std::exception& error) {
        if (parent) DestroyWindow(parent);
        std::cerr << error.what() << "\n";
        return 1;
    }
}
