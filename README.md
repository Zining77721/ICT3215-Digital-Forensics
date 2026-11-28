# NothingThere

NothingThere is a Windows application for managing files in a compatible SATA
hard disk's Host Protected Area (HPA). It prepares the disk, provides a folder
interface backed by a custom filesystem, and controls exposure, persistent
concealment and verified destruction of the reserved storage.

**New here? [Start with the Windows user guide](USER_GUIDE.md).** It walks you through choosing a reader, identifying your spare drive and recovering your first test file.

## Build and launch

To use the supplied Windows app, extract the entire repository and run `NothingThere.exe` as administrator. To rebuild from source and run the software tests, open PowerShell in the project directory:

```powershell
.\build.ps1 -IncludeTests
.\tests\run_tests.ps1
.\NothingThere.exe
```

Building requires Visual Studio C++ tools and the Windows SDK. Run the app as
Administrator. Preserve this folder layout when copying the prebuilt app.

- `NothingThere.exe` opens the graphical interface.
- `bin/nothingthere-ata.exe` identifies disks, performs ATA operations and checks capacity.
- `bin/nothingthere-store.exe` handles filesystem operations.
- `disk_workflow.ps1`: preparation, opening, concealment and reclamation workflows.
- `export_zip.ps1`: verified private 7z export with encrypted headers and contents.
- `third_party/SharpZipLib/`: MIT-licensed inner AES ZIP writer and licence.
- `third_party/7-Zip/`: bundled 7-Zip writer, runtime library, licence and readme.

Windows Storage PowerShell and the BitLocker WMI provider are required for disk
preparation. Child PowerShell processes use `RemoteSigned` for the bundled local
scripts; machine policy and Group Policy remain authoritative.

NothingThere uses parts of 7-Zip, which is licensed under the GNU LGPL with
additional components described in its bundled `License.txt`. Source and upstream
information are available at [7-zip.org](https://www.7-zip.org/). SharpZipLib is
distributed under the MIT licence. The corresponding licence files ship beside
the runtime dependencies.

The build writes the GUI to the output directory and its backends to the
`bin/` subfolder. The output directory defaults to the project root.
Compiled tests go to `tests/bin/`. Override these locations with
`-OutputDirectory` and `-TestOutputDirectory`. When running tests, pass a custom
application output directory as `-BinaryDirectory` and a custom test output
directory as `-TestBinaryDirectory`.

## Project layout

| Location | Contents |
| --- | --- |
| Project root | GUI executable, runtime scripts, build script, README and generated disk-state records |
| `bin/` | ATA and filesystem backends |
| `src/` | C++ sources, headers and Windows resource file |
| `assets/` | Application icon assets |
| `docs/` | Architecture, hardware acceptance, encryption verification and editor memory cleanup |
| `tests/` | Regression test sources and runners |

`hpa-state-*.json` receipts must stay with the application. They bind its saved
HPA policy to a disk's identity and support reopening and reclamation recovery.
`operation-N.json` records workflow stages; `nothingthere-gui.log` contains
operation diagnostics. File preview contents are excluded from the audit log.
The console uses short progress and error messages. Transport diagnostics,
internal control markers and exit codes remain in `nothingthere-gui.log`.
**Test ATA** continues to show the full hardware checks. Console formatting
does not change file previews or the backend responses used for recovery.
`hpa-state-*-open.json` retains a detected vault size before Open temporarily
exposes native capacity. It allows retrying a failed unlock without guessing the
size, including when no persistent-policy receipt exists. The hint is bound to
the drive identity and native capacity; password and filesystem verification
are still required. It does not certify persistent concealment or authorize
erasure. Successful concealment or reclamation clears the hint.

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
3. In **HPA Storage**, click **Create vault** and confirm. The workflow
   shrinks the NTFS partition/filesystem if necessary, preserves a 1 MiB gap,
   verifies the boundary, takes the disk offline and initialises the filesystem
   in the reserved final sectors. An existing filesystem is protected against
   accidental reinitialisation.
   In **Create vault password**, enter and confirm a password of 12-128 printable
   ASCII characters. New HPA vaults are always encrypted in NTHFS3 format.
   The **Optional password
   lockout** section has **Failed attempts**, **Count failures within (minutes)**,
   and **Lockout duration (minutes)**. Leave **Failed attempts** blank for unlimited
   retries. Encryption passwords are not stored on disk and cannot be reset.
4. Manage files in the open editing session. Source and export files should be
   on another accessible volume because the selected disk's NTFS volume is offline.
   Successful file edits are saved immediately.
5. Click **Close & hide vault**. The workflow verifies stored files, applies the
   saved hidden boundary and checks ATA, driver, Windows and available SCSI capacity
   views before bringing the normal NTFS volume online.
6. To access the stored files again, click **Open vault** and enter the same
   password. Leave it blank only for an existing unencrypted vault. The app derives the
   reserved size from the active HPA boundary or a matching saved receipt, verifies
   the filesystem and fills **HPA size** automatically. Disk identity and size are
   pinned during editing and remain pinned while a Close is incomplete.

Windows' shrink limit can be smaller than the free-byte count shown in Explorer
because some filesystem data cannot be relocated. The app refuses a request
that exceeds the supported shrinkable range.

### When Prepare reports an active MBR partition

An MBR partition can be marked **active** even when Windows is running from
another drive. The flag identifies the partition a legacy BIOS boot process
can use to start the system. To protect potentially bootable disks, **Prepare
HPA storage** checks this flag before shrinking NTFS. If it finds an active
partition, it stops before resizing the partition or creating HPA storage.
The drive can therefore pass **Test ATA** and still fail this layout check.

If the drive needs to remain bootable, keep the active flag and use a different
data drive. For a dedicated drive that will never need to boot:

1. Use **Detect disks** and **Test ATA** to confirm the drive's model, serial
   and current disk number. If Prepare left it offline, use **Disk Tools →
   Bring online**.
2. In administrator PowerShell, inspect the partition named in the error.
   The example uses disk 2, partition 1. Substitute the verified numbers from
   your own system.
   ```powershell
   Get-Partition -DiskNumber 2 -PartitionNumber 1 |
       Select-Object DiskNumber, PartitionNumber, IsBoot, IsSystem, IsActive
   ```
3. If `IsBoot` and `IsSystem` are both `False` and `IsActive` is `True`,
   clear the active flag on the confirmed data partition.
   ```powershell
   Set-Partition -DiskNumber 2 -PartitionNumber 1 -IsActive $false -ErrorAction Stop
   ```
4. Repeat the inspection and verify that `IsActive` now reads `False`. Run
   **Disk Tools → Plan / shrink check**. Once it reports `READY`, run
   **Create vault** again.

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
| **View / edit text** | Opens the CRC-verified file in a separate editor. **Save to vault** replaces the same file and refreshes the list. Closing with unsaved edits prompts before discarding them. |
| **Export copy** | Saves a copy of the selected file to an accessible volume. |
| **Export private 7z** | Exports the complete current tree inside a 7z AES-256 container with encrypted headers. Neither original names nor contents can be listed without the current vault password. |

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

## Encryption and password behaviour

New HPA vaults require a password of 12-128 printable ASCII characters and use
encrypted NTHFS3 storage. Blank passwords are rejected before disk preparation
or creation. They remain supported only for opening and closing existing
unencrypted vaults. Blank input cannot unlock an encrypted vault or remove its encryption.

At vault creation, leave **Failed attempts** blank for unlimited retries, or
enter 1–999 attempts and an attempt window and lockout duration of 1–10,080
minutes each. For example, 3 attempts within the last 10 minutes can trigger a
5-minute lockout. Failures age out individually. A successful unlock resets the
count, and expiry gives the user a fresh set of attempts. The console shows the
unlock time during a cooldown. Existing policies keep their original cumulative
behavior, and existing vaults without a saved policy keep unlimited retries.

The policy and cooldown are stored in a local `hpa-state-*-unlock.json` receipt
next to the app, so they survive restarts of the same installation. This is an
app-level control. Other installations and tools with raw disk access can bypass
it, and the setting does not limit offline guesses against a copy of the vault.

Password-protected vaults use NTHFS3. Every file is encrypted
independently with AES-256-GCM. A 256-bit key is derived from the password and a
random per-vault salt using PBKDF2-HMAC-SHA256 with 600,000 iterations. Every
file has a random 96-bit nonce and a 128-bit authentication tag. The backend
returns plaintext only after authenticated decryption succeeds. The metadata snapshot is protected by
HMAC-SHA256, so unauthorised changes are detected.

In encrypted vaults, file contents and signatures are ciphertext in the HPA. A raw disk viewer or
forensic acquisition can still reveal that a NothingThere vault exists and can
see current paths, logical sizes, timestamps and allocation metadata. This
version protects file contents, not metadata secrecy or plausible deniability.
The password is supplied through standard input to the GUI workflow and is never
placed on its command line or in its audit log. The GUI retains its main password
buffer while the vault is open and overwrites that buffer after a successful close
or normal application exit. This does not guarantee erasure of every copy held by
Windows or a child process.

| Stored information | Protection in the HPA |
| --- | --- |
| File payload bytes and recognizable signatures | AES-256-GCM encrypted independently per file |
| File integrity | 128-bit GCM authentication tag plus CRC-32 verification |
| Password | The vault stores the salt and a password verifier. The password remains in application memory during an open session. |
| Filenames, paths, logical sizes, timestamps and allocation extents | Readable metadata, but covered by HMAC-SHA256 against undetected modification |
| Per-file 96-bit nonces, GCM tags, vault salt and iteration count | Stored openly as required cryptographic parameters; they do not reveal the key |
| Deleted/replaced HPA sectors | May retain old ciphertext until reused; plaintext file bytes were not written there by NTHFS3 |
| Individual exported copies and original source files | Plaintext outside the HPA and outside this protection boundary |

Accordingly, general hex editors, Autopsy, file carvers and signature scanners can
identify the vault and its metadata but cannot directly reconstruct an encrypted
payload. This conclusion assumes a strong password, correct implementation and no
plaintext copy elsewhere; password guessing, live-memory capture or an implementation
flaw remain distinct attack paths.

Existing NTHFS1 v1/v2 vaults are unencrypted. To migrate one, export and verify
the files you need, reclaim the old reservation, create a new password-protected
vault and import the verified files. Merely opening an old vault does not
encrypt it. **Close & hide vault** can verify and conceal an already-open legacy
vault so it is not stranded exposed; the console displays an explicit warning
that its contents remain unencrypted. When opening or closing any unencrypted
vault, leave the password field blank to select explicit legacy access.
New unencrypted HPA vaults cannot be created. Source files and exported copies outside the HPA are also ordinary
plaintext files and must be handled separately.

See [Encryption verification](docs/ENCRYPTION_VERIFICATION.md) for the exact
functional and raw-byte acceptance procedure.

## Plaintext memory cleanup

The text editor reduces plaintext remnants by overwriting selected memory buffers
with zero bytes (`00`) using `SecureZeroMemory` before releasing them. It does not
fill memory with random junk or overwrite the entire process.

- Text decoding/encoding strings, save drafts and GUI task input/output buffers
  use a wiping allocator. Old allocations are also overwritten when these buffers
  grow, and clearing a protected string erases its retained capacity.
- The raw editor response is cleared after decoding. The decoded document copy
  is cleared after the text has been loaded into the Windows editor.
- When the editor closes, its active text buffer is replaced with an empty buffer;
  the detached buffer is then overwritten and freed. Windows also discards the
  undo history, but this is not a verified overwrite of its private undo storage.
- Backend decrypted-file and save buffers receive similar cleanup. Temporary
  pipe and file-content sector buffers are overwritten at scope exit.

Cleanup happens when each buffer is no longer needed, rather than only when the
whole app exits. A failed save keeps the draft visible for recovery. Once wiped
memory is released, it may be reused for other data, so it need not remain zero
in a later dump. A native editor-buffer cleanup failure is reported in the audit
log without including the document contents.

**This reduces plaintext retention; it does not make the app memory-dump proof.**
Plaintext is present while the editor displays the document and can be captured
in a live dump. Paths and filenames can remain readable. Windows-managed copies,
previous native editor allocations, undo/rendering storage, clipboard history,
paging/hibernation and copies in other processes are outside a comprehensive
erasure guarantee. Force-killing the app, crashes or power loss can bypass cleanup.
Previously captured dumps, original files and exported copies are not erased.

### Checking memory dumps

1. Use a harmless text file containing a unique marker such as
   `HPA_MEMORY_TEST_7F4C19_SECRET`; do not put the marker in its filename.
2. Run one build at a time. With the marker visibly displayed in the editor,
   capture a full dump of the GUI process (`NothingThere.exe`) using its
   current PID. This is the control capture: the marker should be recoverable.
3. Close only the text editor, leave the main app running, and immediately capture
   a second full dump. Afterwards, conceal the HPA and exit normally. If comparing
   two builds, repeat both captures with a fresh instance of the second build.
4. Search each entire dump for the marker in both ASCII/UTF-8 and UTF-16LE. In a
   hex editor, dots between UTF-16LE letters usually represent zero bytes, not
   literal periods; use Unicode text search or the corresponding hex bytes.

If the marker is absent from the second dump, report that it
was not found in that capture, rather than claiming every copy was securely
erased. Ordinary memory reuse can also remove a marker in an older build.

The automated cleanup tests inspect selected allocations after zeroing but before
deallocation, while they are still valid to read. This directly checks buffer
overwriting, rather than inferring it from dump-file offsets. See
[Plaintext memory cleanup](docs/PLAINTEXT_MEMORY_CLEANUP.md) for implementation
coverage and verification limits.

## Storage allocation and compatibility

NTHFS3 uses the same reusable sector allocator as NTHFS1 format v2. A file can occupy several
separate free ranges. Deletion and successful replacement release allocations
for subsequent imports. The GUI console shows free bytes. The detailed backend
listing also gives allocated and free sector counts.
Releasing storage does not securely erase its contents.

CRC-protected metadata snapshots describe the live tree. Small snapshots fit in
the superblocks; larger snapshots use linked metadata sectors. The allocator
reserves space for a subsequent metadata commit so a full store can still delete
entries. Replacements require temporary free space for their new contents while
the committed contents remain intact.

File-backed developer images can still use NTHFS1 for compatibility tests. The
reader supports NTHFS1 v1 stores. Reading preserves their format; a successful
edit validates their live data and upgrades them to v2 before releasing allocations.
Upgraded stores require a format-v2-capable backend. A completely full v1 store
with metadata too large to fit inline may lack safe upgrade space. Export and
verify a backup before explicitly rebuilding such a store; the app refuses an
unsafe upgrade.

A batch publishes a single complete metadata snapshot. After an interrupted
write, reopening selects a complete committed state, assuming the device honours
ordered writes and flushes. The GUI clears potentially stale rows and requires
**Open vault** before more edits. Check the committed result before retrying:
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

After an idle period, Windows may bring the disk online, the drive may return to
its saved concealed capacity, or the USB connection may briefly stop responding.
If this happens before a file operation starts, the app attempts **Open vault**
once for the current session and gives the drive a short time to become queryable.
It checks the same disk number, ATA serial, Windows disk identity, native capacity
and HPA size, takes the disk offline, and verifies the stored files. The pending
action then runs with the original selection and any unsaved text.

If recovery fails, inspect the log. If the disk number changed, use **Detect
disks**, select the returned drive and use **Open vault**. An interrupted
write requires reopening and checking the stored result before deciding whether
to retry it.

A process crash without a drive power reset can leave the HPA exposed. Automatic
crash/restart reconcealment is not implemented. A saved power-on boundary is expected
to return after power loss, subject to confirmation on the actual drive and adapter.

## Destroy and reclaim

**Erase & reclaim** first detects the reservation with read-only queries. The
confirmation shows the selected drive, ATA serial and detected size in MiB; the
HPA size input is not used for this button. Detection uses the active HPA boundary,
a matching saved persistent reservation, or a matching pending erasure/reclamation
receipt. Missing or conflicting evidence stops the operation. An Open recovery
hint alone cannot authorize automatic destruction.

Cancelling the confirmation makes no disk changes. After confirmation, the
workflow checks the detected target again before erasing. Destroy continues to
require confirmation rather than the vault password. Direct command-line Destroy
calls still require an explicit original `-SizeMiB`; `-Action DetectDestroy`
provides a read-only size and target for callers that implement confirmation.

In **Disk Tools**, **Erase & reclaim** performs a confirmed workflow:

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
**Erase & reclaim** detects the original reservation and resumes with read-only identity,
layout, capacity and complete zero checks. Changed data, size or identity prevents
extension. Successful extension clears the checkpoint. `operation-N.json` is a
diagnostic record; the HPA receipt supplies the guarded reclamation state.

## Private 7z export

Use **Export private 7z** on a vault containing only ordinary entries. A whole-vault
export that encounters an armed entry can permanently erase the vault.
On success, the GUI shows **Archive exported** and the diagnostic log records
`PRIVATE 7Z EXPORT PASS`. The export uses the current encrypted-vault password,
so no password is placed on a command line or in the log. It preserves the live
hierarchy, filenames, empty folders/files and supported timestamps. Contents are
authenticated by the inner WinZip AES-256 layer and were already authenticated and
CRC-checked while being read from NTHFS3. The outer 7z AES-256 layer encrypts its
header, hiding the inner archive name and all original metadata until unlocked.
The editing session stays open and the normal volume stays offline.

The GUI's private archive export requires an encrypted vault because it uses
the vault password. For unencrypted storage, **Export copy** remains available;
the export script also supports a separate archive password through
`-ArchivePasswordStdin`.

The backend holds the source exclusively while streaming a verified snapshot to
`export_zip.ps1`. SharpZipLib first produces an already encrypted inner archive;
the bundled 7-Zip writer then wraps it in a header-encrypted 7z container. Failure
removes owned staging data and preserves an existing destination. No plaintext
file data or extracted working directory is written. Use 7-Zip to open the outer
archive, then open `Protected contents.zip`; both layers use the same vault password.
The two layers deliberately trade one extra open/extract step for filename privacy
without placing plaintext files on disk during export.

## Command-line filesystem access

Direct filesystem commands require a prepared, offline disk with native ATA
capacity exposed. The GUI coordinates disk preparation and capacity changes
through `disk_workflow.ps1`. For normal interactive access, use **Open vault** in
the GUI. For the backend's supported syntax, run the following from the application folder:

```powershell
.\bin\nothingthere-store.exe
```

For encrypted physical access, the GUI supplies the backend's `--password-stdin`
option and a length-framed password over a pipe. Existing unencrypted vaults
use the explicit `--legacy-no-password` mode. The backend also supports file-backed
images for software testing. Use the GUI's **Erase & reclaim** for
coordinated erasure, permanent capacity restoration and NTFS extension.

### Destructive tripwire files

With an encrypted HPA vault open, click **Create tripwire file** beside **Import
file**. The button is disabled when no encrypted vault is open.
Accept the warning that the bait arms permanent erasure of **all files
and folders in this HPA vault**. The warning defaults to No. NothingThere generates
new text in memory, with a random size from **1 to 16 KiB**, and stores it as
`Tripwire.txt` in the selected directory. Existing names are skipped using
`Tripwire (2).txt`, `Tripwire (3).txt`, etc. No source file or import option is used.
Available space and metadata reserves are checked before committing a new entry.
If space is limited, the random-size upper bound is reduced; less than 1 KiB of
available data space is refused.

The normal Rename action can change the full name, including its extension or
removing the extension entirely. Renaming preserves the generated bytes, size and
armed status. The size is randomised once, at creation. Creation refreshes the
list without previewing the file; a collapsed destination stays collapsed.
Erasure is the only physical-tripwire response; there
is no duration setting.

Previewing/editing the bait, exporting a copy of it, or exporting the whole vault
as private 7z triggers erasure automatically, with no further confirmation. The
backend refuses the read/export before returning file data. The GUI then runs a
disk-identity/session-checked workflow that overwrites the complete reserved
region with zeros, flushes and reads it back to verify every byte, then conceals
the erased region. The HPA reservation and normal partition size are retained.
The GUI shows neutral progress while the operation runs. It reports that vault
contents are gone only after the backend confirms erasure and verification.
Incomplete-operation and concealment failures remain visible. The diagnostic
log retains the trigger and full workflow output.
Listing, selecting, renaming, moving, deleting and verifying files do not trigger
erasure. The tripwire flag survives renames, moves and content replacement.

**Existing timed tripwires also erase when accessed through this build.** Their
old duration is ignored. Use the GUI, backends and scripts from the same checkout.
Raw readers and modified clients can bypass application triggers; this is not
a disk-controller rule. A direct backend invocation reports the erasure event
and refuses access, but only the GUI starts the destructive workflow.

Before reporting a trigger, the backend writes and verifies password-authenticated
erasure markers in both vault header sectors and the final reserved sector. The
markers bind the erase to the ATA serial, native capacity and reserved size. Any
surviving marker blocks normal access, including fallback to an unmodified backup
header. A fresh installation needs no local receipt to enforce that refusal. The
final-sector discovery anchor also identifies the reserved size when native
capacity is exposed. It is a read-only location hint; recovery authenticates the
marker before writing. Interrupted marker writes fail closed where a marker
prefix survives. Disconnecting before the first marker persists can still prevent
the pending state from reaching the disk.

Erasure retains all marker sectors until the remaining region has been flushed
and verified zero, then clears the header markers and finally the discovery
anchor. An interrupted erase may be incomplete, but its surviving markers remain
portable. A local `hpa-state-*-tripwire-erase.json` checkpoint supplies additional
recovery information. After restarting, use **Open vault** on the same drive to
load pending recovery, then click **Close & hide vault**. An unfinished erasure
requires the original password. After verified erasure, Close can retry without a
password. It read-verifies zeros before concealing the reservation and refuses
changed data. If the app asks you to reconnect drive power, leave it open so it
can verify capacity and resume Close.

Command-line Close recovery requires the original size, exact serial and
`-Confirmed`. Supply `-PasswordStdin` for an unfinished erasure. A completed
tripwire leaves no usable vault filesystem. Recreate storage only after recovery
and normal reclamation are done.

If Open finds no vault header, it restores a known saved HPA boundary and returns
the normal volume online if it was online before the attempt. If recovery fails,
Open stays disabled until Close & hide vault completes. For an erased reservation
left exposed by an older build, Close can restore concealment after verifying the
entire reserved region is zero; it does not erase it again.

## Limits and verification

New HPA vaults use NTHFS3 encryption; existing legacy vaults remain
unencrypted. The text editor supports UTF-8
files up to 1 MiB, including ASCII and UTF-8 with a byte order mark. Other
encodings without NUL bytes open read-only using the Windows code page. Export
larger files or files containing NUL bytes for external editing. Editor reads
and saves use process pipes without creating a plaintext working file.
Timestamps are stored internally and
used for ZIP entries; the file list displays Name, Type and Bytes. Imports, exports
and operation logs can leave data or metadata on accessible host volumes.

Software tests cover filesystem operations, hashes, corruption detection, reusable
allocation, metadata reserves, full-store deletion, format upgrades, whole-batch
publication, interrupted/torn writes, bounded file-backed regions, GUI state and
mocked disk workflows. Physical ATA behaviour, actual NTFS resizing, power-loss
persistence and end-to-end hardware interruption recovery require acceptance tests.

See [Architecture](docs/ARCHITECTURE.md) for implementation details and
[Hardware acceptance](docs/HARDWARE_TEST.md) for the physical validation checklist.
