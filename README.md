# NothingThere v0.4

Windows persistent HPA research prototype with direct filesystem editing, automatic NTFS
shrinkability checks and shrinking, and verified destruction followed by NTFS extension.

From this repository in PowerShell:

```powershell
.\ata-reader-test\build.ps1 -IncludeTests
.\ata-reader-test\tests\run_tests.ps1
.\ata-reader-test\NothingThereApp-v0.4.exe
```

The GUI requests Administrator access. `ata-reader-test/NothingThereApp-v0.4.exe`
is the current application launcher. Keep its two backend executables, the
`disk_workflow.ps1` and `export_zip.ps1` helpers, and generated `hpa-state-*.json`
receipts alongside it.

## Project layout

- `ata-reader-test/`: runnable application, helper scripts, build script and runtime records.
- `ata-reader-test/src/`: C++ sources, headers and Windows resource file.
- `ata-reader-test/assets/`: application icons.
- `ata-reader-test/docs/`: architecture, hardware checklist and historical reference.
- `ata-reader-test/tests/`: test sources and runners; compiled tests go in `tests/bin/`.
- `Test Evidence/screenshots/`: captured application screens.
- `Test Evidence/test-results/`: saved software test results.
- `Test Evidence/logs/`: archived diagnostic logs.
- `Test Evidence/vault.nth`: retained local image from the earlier workflow.
- `df_proposal.pdf`: project proposal.

The default build writes the application into `ata-reader-test/`; it does not
create a `dist` folder. `-OutputDirectory` can select a separate application
output folder, and `-TestOutputDirectory` selects the compiled test folder.
The test runner accepts corresponding `-BinaryDirectory` and
`-TestBinaryDirectory` overrides.

Read [the current usage guide](ata-reader-test/README.md) and
[hardware acceptance checklist](ata-reader-test/docs/HARDWARE_TEST.md).
Software tests do not establish safe operation on physical hardware.
Use the disposable project drive for hardware acceptance testing.

Concealment now saves a non-volatile HPA boundary. Opening temporarily exposes
native ATA capacity; routine closing reapplies the saved boundary without another
non-volatile write. If the bridge retains its old SCSI size, v0.5.2 attempts one
targeted USB port cycle, re-identifies the drive even if its number changed, and
verifies ATA/SCSI/Windows capacity before continuing. Unsupported or unsuccessful
cycles retain the manual reconnect fallback. Keep the generated `hpa-state-*.json`
receipts with the app. They record accepted commands and session state, not proof of
power-cycle survival. Legacy volatile filesystems migrate on their next Close without reformatting.

In v0.5.2 the GUI waits up to 60 seconds for a required physical reconnect and
resumes the same operation automatically. A pending reclamation receipt lets a
later retry verify the erased range without wiping it again. NTFS extension still
requires matching drive identity, native capacity and a fresh read-only zero check.

Open now detects the vault size from the active ATA HPA, or the matching saved
receipt if native capacity is temporarily exposed. It verifies the filesystem
before opening and locks the size field until Close & conceal HPA completes successfully.

Export all as ZIP copies the current HPA files and folder structure into one
compressed archive, preserving empty folders and checking file integrity. Keep
the bundled export_zip.ps1 helper with the app; no extracted working directory
is created during export.
