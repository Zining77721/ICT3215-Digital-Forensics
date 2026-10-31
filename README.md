# NothingThere v0.5.1

NothingThere is a Windows application for managing files in a compatible SATA
hard disk's Host Protected Area (HPA). It prepares the disk, provides a folder
interface backed by a custom filesystem, and controls exposure, persistent
concealment and verified destruction of the reserved storage.

## Build and launch

Run from the project directory in PowerShell:

```powershell
.\build.ps1 -IncludeTests
.\tests\run_tests.ps1
.\NothingThereApp-v0.5.1.exe
```

Building requires Visual Studio C++ tools and the Windows SDK. Run the app as
Administrator. Keep these runtime files together in the project root:

- `NothingThereApp-v0.5.1.exe`: graphical interface.
- `nothingthere.exe`: disk identification, ATA operations and capacity checks.
- `nothingthere-store.exe`: filesystem operations.
- `disk_workflow.ps1`: preparation, opening, concealment and reclamation workflows.
- `export_zip.ps1`: compressed file-tree export.

Windows Storage PowerShell and the BitLocker WMI provider are required for disk
preparation. Child PowerShell processes use `RemoteSigned` for the bundled local
scripts; machine policy and Group Policy remain authoritative.

The build writes application executables to the root and compiled tests to
`tests/bin/`. `-OutputDirectory` and `-TestOutputDirectory` override those locations.
The test runner accepts `-BinaryDirectory` and `-TestBinaryDirectory`.

## Project layout

| Location | Contents |
| --- | --- |
| Project root | Runtime files, build script, README and generated disk-state records |
| `src/` | C++ sources, headers and Windows resource file |
| `assets/` | Application icon assets |
| `docs/` | Architecture reference and hardware acceptance checklist |
| `tests/` | Regression test sources and runners |
| `df_proposal.pdf` | Project proposal |

`hpa-state-*.json` receipts must stay with the application. They bind its saved
HPA policy to a disk's identity and support reopening and reclamation recovery.
`operation-N.json` records workflow stages; `nothingthere-gui.log` contains
operation diagnostics. File preview contents are excluded from the audit log.

## Supported hardware and layouts

Use a disposable, non-system SATA drive connected through a USB-to-SATA adapter
that supports the required ATA commands. The supported physical path requires:

- HPA support and credible native/current ATA capacity queries.
- 512-byte logical sectors and native capacity of at most 128 GiB.
- A non-system, offline disk for direct filesystem access.
- RAW or MBR partition layout.

Automatic shrinking and extension support one healthy, unencrypted, non-active
primary NTFS data partition on MBR. GPT, dynamic, multi-partition, boot/system
and encrypted layouts are refused. RAW disks can hold HPA storage; the workflow
leaves their normal area unformatted.

## Prepare and open storage

1. Click **Detect disks**, select the intended disk from the dropdown, then click
   **Test ATA**. Check its model, capacity and serial. The dropdown includes the
   connection type and reported identity; a successful ATA test fills the ATA
   serial field.
2. Enter **HPA size** in whole MiB. In **Disk Tools**, run **Plan / shrink check**
   with native capacity exposed and the disk online. It queries Windows' supported
   shrink limit and reports a plan without resizing the disk.
3. In **HPA Storage**, click **Prepare HPA storage** and confirm. The workflow
   shrinks the NTFS partition/filesystem if necessary, preserves a 1 MiB gap,
   verifies the boundary, takes the disk offline and initialises the filesystem
   in the reserved final sectors. An existing filesystem is protected against
   accidental reinitialisation.
4. Manage files in the open editing session. Source and export files should be
   on another accessible volume because the selected disk's NTFS volume is offline.
   Successful file edits are saved immediately.
5. Click **Close & conceal HPA**. The workflow verifies stored files, applies the
   saved hidden boundary and checks ATA, driver, Windows and available SCSI capacity
   views before bringing the normal NTFS volume online.
6. To access the stored files again, click **Open HPA files**. The app derives the
   reserved size from the active HPA boundary or a matching saved receipt, verifies
   the filesystem and fills **HPA size** automatically. Disk identity and size are
   pinned during editing and remain pinned while a Close is incomplete.

Windows' shrink limit can be smaller than the free-byte count shown in Explorer
because some filesystem data cannot be relocated. The app refuses a request
that exceeds the supported shrinkable range.

## Manage files and folders

The **Name** column displays short names with indented children. Opening storage
shows root files and collapsed root folders. Only clicking a folder's arrow
expands or collapses it. Clicking a row selects it; double-clicking starts renaming.
Expansion is preserved through edits, renames and moves and resets when the
session closes. Imports and moves into collapsed destinations leave them collapsed.

Folder **Bytes** values include all contained files recursively. File rows show
their own logical sizes. The backend retains complete paths for every operation,
including collision checks against collapsed contents.

| Action | Behaviour |
| --- | --- |
| **Create folder** | Creates `New Folder`, then the first available numbered name such as `New Folder (2)`. Keeps the current selection, so repeated clicks create siblings. |
| **Import file** | Opens a file picker and imports the selected file immediately using its filename. Existing destination files require replacement confirmation. |
| Explorer drop | Imports one or multiple files of any type. A folder row in any column targets that folder; empty list space targets the root. |
| **Rename** or double-click | Opens the native Windows name editor. Enter saves and Escape cancels. Folder contents keep their relative paths. |
| Internal drag | Moves a file or populated folder into a destination folder, or to root when dropped on empty space. Target highlighting and edge scrolling help navigation. |
| **Delete** | Deletes the selected file or empty folder. |
| **View selected .txt** | Displays CRC-verified text up to 1 MiB. Files containing NUL bytes must be exported for viewing. |
| **Export copy** | Saves a copy of the selected file to an accessible volume. |
| **Export all as ZIP** | Exports the complete current tree, including empty files and folders, to one compressed archive. |

For **Create folder** and **Import file**, a selected folder is the destination.
A selected file uses its parent folder; no selection uses root. Click empty list
space to clear the selection. Folder numbering is local to the destination and
skips names occupied by either files or folders.

A dropped batch is validated in full before writing. This includes source access,
duplicate destination names, replacement decisions, padded file data, metadata
and its reserve. Cancelling any replacement cancels the batch. If the batch does
not fit, none of its files are imported. Directory drops, file-row targets and
column-header targets are refused.

Moves refuse occupied destinations and placing a folder inside itself or its
descendants. Escape, right-click or dropping outside the list cancels a move.
Dropping into the current parent leaves the item in place.

## Storage allocation and compatibility

NTHFS1 format v2 stores data in reusable sector extents. A file can occupy several
separate free ranges. Deletion and successful replacement release allocations
for subsequent imports. The console reports allocated/free sectors and free bytes.
Releasing storage does not securely erase its contents.

CRC-protected metadata snapshots describe the live tree. Small snapshots fit in
the superblocks; larger snapshots use linked metadata sectors. The allocator
reserves space for a subsequent metadata commit so a full store can still delete
entries. Replacements require temporary free space for their new contents while
the committed contents remain intact.

The reader supports NTHFS1 v1 stores. Reading preserves their format; a successful
edit validates their live data and upgrades them to v2 before releasing allocations.
Upgraded stores require a format-v2-capable backend. A completely full v1 store
with metadata too large to fit inline may lack safe upgrade space. Export and
verify a backup before explicitly rebuilding such a store; the app refuses an
unsafe upgrade.

A batch publishes a single complete metadata snapshot. After an interrupted
write, reopening selects a complete committed state, assuming the device honours
ordered writes and flushes. The GUI clears potentially stale rows and requires
**Open HPA files** before more edits. Check the committed result before retrying:
the interrupted operation may already have succeeded. Capacity may still be exposed.

## Persistent concealment and capacity verification

Opening temporarily restores native ATA capacity while preserving the saved
power-on HPA boundary. The normal NTFS volume stays offline and file access uses
bounded ATA/SAT reads and writes with flushing and read-back verification.

Closing establishes or reapplies the saved hidden boundary. Persistent commands
can be limited to one per drive power cycle. The workflow uses the matching receipt
and active ATA boundary to determine the required command. Receipt identity
mismatches are refused; persistence after actual power loss requires hardware
verification.

Before bringing NTFS online, the workflow compares ATA visible capacity, the
physical disk-driver length, Windows Storage size and a fresh SCSI capacity
response when supported. It repeats the capacity check after the online transition.
**Bring online** in **Disk Tools** uses the same guarded capacity checks.

If a persistent command succeeds but capacity views disagree, the workflow tries
one USB port cycle targeted to the selected adapter. Safe mapping requires one
unambiguous descendant disk and a matching identity; composite, multi-LUN and
ambiguous devices are refused. Returned devices are re-identified, and a changed
disk number is updated before further commands.

If verification still fails, the GUI displays **Reconnect drive power now** and
waits up to 60 seconds. Leave the app open and reconnect drive power as instructed;
the workflow resumes after identity and capacity verify. On timeout, inspect the
result, detect/select the returned disk and retry the indicated operation with
the original size and serial. A capacity mismatch keeps the verified disk offline.

**Test ATA** reports USB mapping availability without cycling the port. CLI
capacity diagnostics include `--usb-cycle-info` and `--refresh-capacity`, with disk
number and exact ATA serial; the mapping query also takes `--expected-bytes`.
A port cycle requires its explicit confirmation.

## Interrupted sessions

A disk reset, reconnection or external HPA change can invalidate an editing
session. Source guards refuse access, clear the file list and retain the pinned
ATA identity and size. Detect and select the returned disk if its number changed,
then use **Open HPA files** to verify the stored tree before retrying the operation.

File mutations are never automatically replayed after an error. An interrupted
write requires checking which state committed. A stale capacity/identity refusal
requires revalidating the source. Use the diagnostics to distinguish these cases.

A process crash without a drive power reset can leave the HPA exposed. Automatic
crash/restart reconcealment is not implemented. A saved power-on boundary is expected
to return after power loss, subject to confirmation on the actual drive and adapter.

## Destroy and reclaim

In **Disk Tools**, **Destroy & reclaim** performs a confirmed workflow:

1. Verify disk identity, HPA size and partition boundaries; take the disk offline.
2. Expose native capacity and overwrite the complete reserved range with zeros.
3. Flush and read back every byte to verify zeroing.
4. Permanently restore the native capacity and verify ATA/Windows capacity views.
5. Bring the disk online and extend the existing NTFS partition/filesystem to
   Windows' supported maximum, preserving its starting offset.
6. Verify the resulting partition size. For RAW disks, native space remains available.

Extension requires verified zeroing, accepted permanent HPA removal and matching
capacity. Failure leaves the verified device offline where possible. A completed
shrink is not automatically rolled back after a later failure.

After verified erasure and accepted native restoration, `ReclaimMiB` in the saved
receipt identifies pending extension work. If reconnection waiting expires,
**Destroy & reclaim** with the original size resumes with read-only identity,
layout, capacity and complete zero checks. Changed data, size or identity prevents
extension. Successful extension clears the checkpoint. `operation-N.json` is a
diagnostic record; the HPA receipt supplies the guarded reclamation state.

## ZIP export

**Export all as ZIP** asks for a destination and reports **ZIP EXPORT PASS** after
publishing a complete archive. It preserves the live hierarchy, filenames, empty
folders/files and timestamps within ZIP's supported range. Contents are CRC-checked.
The editing session stays open and the normal volume stays offline.

The backend holds the source exclusively while streaming a verified snapshot to
`export_zip.ps1`. The helper creates a compressed staging archive beside the
destination and publishes it only after successful completion. Failure removes
the owned staging file and preserves an existing destination. Files are checked
one at a time in memory.

## Command-line filesystem access

Direct filesystem commands require a prepared, offline disk with native ATA
capacity exposed. The GUI coordinates disk preparation and capacity changes
through `disk_workflow.ps1`.

```text
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL list
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL verify
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL mkdir /documents
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL put SOURCE /documents/file.txt
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL get /documents/file.txt OUTPUT
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL rename /documents/file.txt /documents/renamed.txt
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL delete /documents/renamed.txt
```

The backend also supports file-backed images for software testing. Run it without
arguments to inspect its command syntax. Use the GUI's **Destroy & reclaim** for
coordinated erasure, permanent capacity restoration and NTFS extension.

## Limits and verification

File contents are stored without encryption. To modify text contents, export,
edit externally and import the replacement. Timestamps are stored internally and
used for ZIP entries; the file list displays Name, Type and Bytes. Imports, exports
and operation logs can leave data or metadata on accessible host volumes.

Software tests cover filesystem operations, hashes, corruption detection, reusable
allocation, metadata reserves, full-store deletion, format upgrades, whole-batch
publication, interrupted/torn writes, bounded file-backed regions, GUI state and
mocked disk workflows. Physical ATA behaviour, actual NTFS resizing, power-loss
persistence and end-to-end hardware interruption recovery require acceptance tests.

See [Architecture](docs/ARCHITECTURE.md) for implementation details and
[Hardware acceptance](docs/HARDWARE_TEST.md) for the physical validation checklist.
