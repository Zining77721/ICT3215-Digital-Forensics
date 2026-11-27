# NothingThere v0.9.2 hardware acceptance checklist

Use this checklist to validate the complete workflow on a disposable SATA drive
and compatible USB-to-SATA adapter. Run `NothingThereApp-v0.9.2.exe` as Administrator
with its runtime files and HPA receipts together. Record actual results and device
identities for each run. Software and mocked tests do not establish physical
ATA, NTFS resizing, power-loss or USB-adapter behaviour.

These are acceptance criteria. Record the observation, build, adapter and drive for each run. Use an encrypted vault containing only ordinary test files for preview and export tests. Reading an armed entry through the GUI can erase the entire vault, including during whole-vault export. See the [Windows user guide](../USER_GUIDE.md#tripwire-files).

## Baseline

1. Record disk number, Windows identity, ATA model/serial, native/current sectors,
   SCSI/Windows capacity, logical sector size, partition style and NTFS health.
2. Use one healthy, unencrypted, non-active primary NTFS data partition on MBR
   for resize tests. Record its offset and size. Keep known normal files and
   SHA-256 hashes on another volume.
3. Prepare text, binary and empty files, nested directories and names containing
   spaces for file-management checks. Record their hashes outside the test drive.
4. Confirm 512-byte sectors, native capacity at most 128 GiB, HPA support and
   successful ATA pass-through. Record the adapter and Windows display scaling.
5. Choose an HPA size larger than the existing end gap but within the reported
   shrinkable range. Keep that size and the disk identity with the test evidence.

## Disk selection and preparation

1. **Detect disks** must populate the dropdown with correct disk identities.
   Verify selection and **Test ATA** resolve to the intended device and serial.
   Changing the selected disk must require its identity to be tested again.
2. **Plan / shrink check** must report Windows' supported minimum and planned
   NTFS/partition size without changing the disk. Reject invalid size input and
   requests exceeding the supported shrinkable range.
3. Run **Create vault** and confirm the change. Require verified shrinking
   where necessary, a 1 MiB partition-to-HPA gap, the exact requested reserved
   length, and an offline normal volume before filesystem initialisation.
4. Confirm that a blank or mismatched creation password is refused before disk preparation. Use a valid 12–128 character printable ASCII password. Record the optional threshold, failure window and cooldown used, or leave the threshold blank for unlimited attempts.
5. Confirm an existing filesystem is protected against accidental reinitialisation.
   Verify normal-file hashes after the next successful Close/online transition.

## Folder interface and file operations

| Check | Required result |
| --- | --- |
| Initial opening | Root files and collapsed root folders only; short names in the Name column. |
| Folder arrows | Only arrow clicks expand/collapse. Child indentation follows depth, including empty folders. |
| Selection and rename | A single row click selects; double-clicking or Rename opens the native Windows label editor with `WS_BORDER`. |
| Rename controls | Enter saves; Escape cancels. Parent paths stay correct, populated-folder renames preserve children, and occupied/invalid names are refused. |
| Folder totals | Bytes includes recursive file sizes even when descendants are collapsed and updates after file changes. |
| Create folder | Uses root, selected folder or selected file's parent. Names use the first free `New Folder` suffix; repeated clicks preserve the destination. |
| Import file | Opens the picker and imports on selection; cancellation imports nothing. Destination follows the current selection. |
| Explorer drop | Accepts one or multiple files of any type. Folder rows in all columns target the folder; empty space targets root. File/header/outside targets and directory drops are refused. |
| Replacement | Each existing destination requires confirmation. Cancelling any replacement cancels the batch. |
| Internal move | Files and populated folders move to another folder or root with contents and names preserved. Collisions and self/descendant moves are refused. |
| Move cancellation | Escape, right-click, capture loss and outside drops cancel. Target highlighting and edge scrolling work. |
| Delete | Selected files and empty folders can be deleted; populated folders require their contents to be handled first. |
| Text preview | Text up to 1 MiB is CRC-verified before display; binary/NUL-containing content is directed to export. |
| File export | Every exported file matches its source SHA-256, including empty and binary files. |
| Refresh state | Expansion and selected-item identity remain consistent after edits. Imports/moves into collapsed destinations leave them collapsed. |

Repeat row selection and renaming at several depths, in all columns, with duplicate
basenames in different directories and long names. Cancel an edit, switch tabs,
then start another edit. Busy, stale and closed sessions must reject file changes.

Run Explorer drops with the app elevated and Explorer running normally. Repeat at
different window positions, display scalings and secondary monitors where available.
Confirm event position selects the correct root/folder destination. Record hashes
and the drop diagnostics if delivery fails.

## Reusable allocation and batch capacity

1. Repeatedly import, replace, delete and reopen. Record allocated/free sectors
   and bytes from the console. Released storage must remain reusable after reopening.
2. Fill the allowed data capacity and delete a file. Deletion must still work,
   and the released space must accept another import.
3. Create separated free holes and import a file larger than any individual hole
   but small enough for their combined capacity and metadata. Compare all live hashes.
4. Create enough folders to use external metadata snapshots. Repeated metadata
   edits and file deletion must preserve the metadata reserve without leaking space.
5. Try a batch whose files individually fit but exceed combined data, metadata,
   reserve or safe staging capacity. Require refusal with all existing files intact.
6. Replace files with smaller, larger and empty contents. Successful replacement
   must release its prior allocation. A replacement that cannot be staged safely
   must preserve the committed file.
7. Check that folder Bytes values report logical contents and that the console's
   storage accounting includes filesystem allocation overhead.

## Format compatibility

Use a disposable NTHFS1 v1 fixture with known paths, timestamps and hashes. Reading
must preserve its format and bytes. A successful edit must produce a valid v2
store while retaining the live contents. Reopen, reuse the released space and
verify again. The upgraded store must require a format-v2-capable backend.

Test both inline and external metadata. A v1 store without enough safe upgrade
space must remain readable and unchanged after refusal. Keep verified exports
before rebuilding any fixture that cannot upgrade in place.

## Close, conceal and reopen

1. Click **Close & hide vault**. Require filesystem verification and the correct
   persistent HPA policy bound to ATA serial, Windows identity, native size and
   reserved size.
2. Require ATA current capacity to be native capacity minus the reserved range.
   Driver length and Windows Storage size must agree before and after NTFS comes
   online; an available fresh SCSI capacity response must also agree.
3. Compare normal-file hashes and NTFS health with the baseline. The HPA filesystem
   must be inaccessible through ordinary Windows file access while concealed.
4. Enter a different creation-size value, then **Open vault**. Require detection
   of the actual stored size, successful filesystem verification and a locked size
   field throughout editing. An incomplete Close must keep its size pinned.
5. Close/reopen the app between complete conceal/open cycles. Repeat opening when
   native capacity is temporarily exposed and a matching receipt identifies storage.
6. With storage concealed, disconnect/reconnect drive power. Record reduced ATA,
   SCSI and Windows capacity after reconnection; command acceptance alone does
   not demonstrate persistence.
7. Open after reconnection. NTFS must stay offline while bounded ATA/SAT operations
   access the stored files. Compare hashes and close again. Repeat complete cycles.
8. On disposable data, power-cycle an idle open session. Require the saved power-on
   boundary to return, then reopen and verify the file tree and hashes.

## Capacity refresh and USB reconnect

1. Run **Test ATA** and record its read-only USB mapping result. Record whether it identifies one safe port without resetting a device. An unavailable or ambiguous mapping precludes automatic cycling; evaluate manual reconnection separately.
2. After an accepted persistent command, reproduce a stale capacity response.
   Require at most one automatic cycle of the selected adapter's port. Other USB
   devices must remain connected; composite/multi-LUN or ambiguous mappings are refused.
3. Record the returned disk's Windows identity, ATA serial, native/current sectors,
   SCSI capacity and Windows size. A changed disk number must be displayed and
   used for every remaining command.
4. Require capacity agreement before online or extension. A rejected persistent
   command or wrong returned boundary must stop without an automatic SET MAX retry.
5. If capacity still disagrees, require an offline disk and a live **Reconnect
   drive power now** instruction. Reconnect within 60 seconds with the app open;
   require verified automatic continuation without another button click.
6. Let the wait expire on disposable data. Require a paused result and clear
   retry instructions. Detect/select the returned disk and retry the indicated
   workflow with the original identity and size.
7. If actual power reconnection cannot resolve capacity disagreement, record the
   adapter as unsupported for the workflow. If only Disk Management's displayed
   view is stale after verified capacity checks, refresh that view and record it.
8. Exercise wrong identity, ambiguous mapping, unexpected capacity and timeout
   cases in mocks. They must not reset unrelated devices or bring an unverified
   disk online.

## Stale editing sessions

Open vault on the disposable disk, then power-cycle it while idle without
closing the app. Attempt a file action after the saved hidden boundary returns.
A recoverable pre-I/O refusal can trigger one guarded automatic reopen and retry. Verify the same identity and reservation before accepting success. If recovery fails or the disk number changes, expect the GUI to require manual reopening.

After an uncertain write, use **Open vault** and inspect the stored result. A mutation that may have committed must not be replayed automatically. Repeat the source-refusal check for private 7z export.
A verified reopen or Close must clear the stale-session state.

## Private 7z export

Import a tree containing nested and empty folders, empty/text/binary files, spaces
and supported non-ASCII filenames. Replace a file and delete another, then select
**Export private 7z** with no row selected.

Check the GUI archive-export confirmation and the detailed **PRIVATE 7Z EXPORT PASS** in the diagnostic log. Verify the complete current hierarchy, correct filenames,
empty entries and source-matching hashes. Verify timestamps within ZIP's supported
range and compression of repetitive text. NTFS must remain offline and the editing
session open. Reopen storage and repeat the export/hash comparison.

Force an export failure using a disposable corrupted source or invalid destination.
An existing output must stay intact; an incomplete archive must not be published.
The source must remain unchanged, and owned staging files must be cleaned up.

## Destruction and extension

1. Record the partition offset/size. Run **Erase & reclaim**, check the detected HPA
   size and drive identity, then confirm on disposable data.
2. Require exposure, complete zero writes, flushing and read-back verification of
   every byte in the reserved range.
3. Require accepted permanent native restoration and matching ATA/Windows capacity
   before NTFS extension, including when native ATA capacity was already temporarily
   exposed. A rejected persistent change must keep the disk offline.
4. Require HPA disabled and the NTFS partition/filesystem extended to Windows'
   supported maximum while preserving the starting offset. RAW space remains available.
5. Check normal-file hashes and NTFS health. Opening the erased filesystem must
   reject its metadata. Power-cycle and confirm native capacity remains restored.

## Resumable reclamation

1. After verified zeroing and accepted native restoration, reproduce a reconnect
   requirement during Destroy. Reconnect within the wait period and require fresh
   identity, native-capacity and complete read-only zero checks before extension.
2. Allow waiting to expire. Require a Native-mode receipt with pending `ReclaimMiB`.
   After reconnection, retry **Erase & reclaim**, confirming the detected reservation; it must
   verify and extend without rewriting the erased range or repeating persistent removal.
3. Simulate changed erased bytes, wrong size/identity, an active HPA or partition
   overlap in mocks. Each must refuse resumed extension.
4. Successful extension must clear the pending checkpoint. Failed extension or
   timed-out reconnection must retain it for a guarded retry.

## Refusals and interruption recovery

Record refusal of invalid sizes, insufficient shrinkable space, identity mismatch,
incorrect active HPA size, unsupported layouts and encrypted/system disks. Exercise
system-disk and wrong-device changing operations only through mocks.

Use disposable data for controlled interruption during shrinking, file-data writes,
metadata publication, concealment, zeroing and extension. Record what committed,
what remains accessible and the required recovery steps. General disk workflows
can retain completed stages such as a successful shrink after a later failure.

For file transactions, reopening must select a complete committed snapshot. A
multi-file batch must recover consistently. Verify every surviving file and repeat
a write after recovery to exercise root repair before freed sectors are reused.
An uncertain write must clear GUI rows and require reopening before more edits,
with a message that the operation may already have committed and capacity may
remain exposed.

Software failure injection covers write/flush boundaries, torn sectors, metadata
corruption, allocation bounds and sole-root repair. Actual hardware tests must
establish device flush and power-loss behaviour. A process crash without a drive
power reset can leave capacity exposed; automatic startup reconcealment is not
implemented.

## Evidence to retain

Record the app revision, drive/adapter identities, each observed result, ordinary
and stored file hashes, relevant capacity/layout output, and actual recovery steps.
Keep `hpa-state-*.json`, `operation-N.json`, `nothingthere-gui.log` and screenshots
needed to explain each hardware result outside the test disk. Re-identify a returned
device before continuing and use verified reopening to inspect a surviving store.
