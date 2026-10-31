# v0.5 persistent HPA hardware acceptance checklist

Status: the new code builds and has software tests. The direct physical path,
real NTFS resizing and end-to-end GUI workflow require this separate acceptance
run. Do not present mocked tests as hardware evidence.

Use the disposable project SATA drive and compatible USB adapter. Close the old
app. Launch `NothingThereApp-v0.5.exe` as Administrator. Keep the runtime
files and generated hpa-state receipts together. Save logs, screenshots and hashes.

## Baseline

- Record disk number, ATA model/serial, Windows UniqueId, logical sector size,
  native/current sector counts, partition style, offset/size, and NTFS health.
- For the resize test use one healthy, unencrypted primary NTFS data partition
  occupying most of an MBR disk. Keep known ordinary files on it and record
  their SHA-256 hashes. Store the baseline outside the test drive.
- Record actual shrinkable size from Plan / shrink check. Reject unsupported
  layouts or a Windows/ATA capacity disagreement before proceeding.

## Automatic preparation and direct CRUD

1. Choose a vault larger than the existing end gap, within the reported shrink
   limit. Record the target NTFS size. Confirm planning made no changes.
2. Prepare HPA storage. Require successful shrink verification, backend
   boundary verification and direct filesystem initialisation.
3. Check the normal volume is offline. Require partition end <= vault start
   minus 1 MiB and the configured vault length exactly matches HPA size.
4. Import a known text file from the host. Preview, export, replace, rename,
   create/delete directories and verify CRCs. Compare export SHA-256 against
   the original after every relevant round trip.
5. Confirm no new `.nth` working file was created. Confirm the current audit log
   has operation results but no text preview contents.
   Reopen a session containing nested folders. Only root files and collapsed root
   folders should appear in the Name column. Click arrows to expand/collapse;
   check child indentation and short names at several depths, including empty
   folders and identical filenames in different folders. Only arrow clicks should
   change expansion: name/Type/Bytes clicks select, double-clicks rename, and
   Left/Right keys must not expand/collapse. Imports/moves into collapsed folders
   must leave them collapsed. Check recursive Bytes totals for collapsed and
   expanded folders, empty folders, large files, replacement, deletion and moves.
   Check
   selection when collapsing a selected descendant, and expansion after refresh,
   folder rename and folder move. Closing/reopening must reset expansion.
   Confirm hidden descendants still count for name collisions, replacement
   prompts and New Folder numbering. Preview, export, rename, delete and import
   must target the correct full paths despite the shorter displayed labels.
   With the app elevated and File Explorer running normally, drop host files of
   several types onto empty file-list space, then onto a nested folder row, including its
   Type/Bytes columns. Check root/folder destinations, original filenames (also
   test spaces and uppercase `.TXT`), automatic refresh and exported SHA-256.
   Repeat with an existing destination: cancel must preserve it, then confirm
   replacement. Drop multiple files together and compare all exported hashes.
   Try a batch whose files individually fit but whose combined padded data and
   record headers exceed remaining space: no files or replacements should be written.
   Cancelling a replacement for any file must cancel the complete batch. Repeated
   Create folder clicks must keep the original selection and destination, including
   root, nested folders and a selected file's parent. Check the disk selector uses
   a read-only native edit field aligned with the other input fields.
   File rows, headers, directories, duplicate names in one batch,
   a busy operation and a closed session must not start an import. Check Import file
   opens the picker and imports on selection; cancel must import nothing. Real cross-integrity Explorer delivery needs this manual
   acceptance check; synthetic Shell drop fixtures do not establish it.
   Repeat Explorer imports with the app moved away from the screen origin and
   on a secondary monitor where available. Drops reported with screen coordinates
   must resolve to the same root/folder targets; headers/outside points must still
   be refused. Record the Windows display scaling used for this check.
   Verify queued Explorer drops use the Windows event's screen position even
   when the Shell payload point is zero or disagrees with the child list. The
   audit log's `SHELL DROP` line records payload/event coordinates, list bounds
   and the selected destination/refusal. Include that line if delivery fails.
   Double-click file and folder rows (also in the Type/Bytes columns). Confirm
   only the name is editable, Enter saves, Escape cancels, and the parent path
   stays unchanged. Rename a populated nested folder and verify its children's
   paths and exported hashes after reopening. Check duplicate/empty names are
   refused, busy/closed sessions cannot edit, and failed renames retain old rows.
   Renaming must use the native Windows list-view label editor with `WS_BORDER`.
   Check typing long names, clicking away to commit, cancellation on
   tab/session changes, and starting another edit after cancelling one.
   Drag existing HPA files between folder rows and back to root via empty list
   space. Test a populated folder move, spaces in names, non-text files, target
   highlighting and edge scrolling. Escape, right-click, capture loss and drops
   outside the list must cancel. Same-parent drops must be no-ops; collisions,
   file/header targets and folder self/descendant moves must be refused. Reopen,
   verify paths and compare exported hashes; check Explorer imports and inline
   rename still work. Moves must not create local copies of HPA file contents.
6. Close & conceal HPA. Require an accepted persistent SET MAX and a receipt
   matching ATA serial, Windows identity, native size and hidden size.
   Require ATA current < native by the exact configured
   sector count, successful driver/Windows capacity refresh, and Windows disk
   size equal to ATA visible bytes before and after NTFS goes online. Require
   an available fresh SCSI capacity response to match too. Then confirm ordinary-file hashes match
   the baseline. The hidden filesystem has no normal drive letter. If Windows
   retains native capacity, require exactly one automatic cycle of the selected
   USB port, successful re-identification and verified reduced capacity before
   resuming. If unsupported, require Reconnect required and offline state;
   disconnect drive power, reconnect, re-detect its number and retry Close without
   another non-volatile command. Reconnection must retain the reduced ATA boundary.
7. Change HPA size to 64 (or clear it), then Open the 150 MiB vault. Require
   automatic detection of 150, successful verification/export and a disabled size
   field throughout editing. Close & conceal HPA must preserve the 150 MiB boundary and
   unlock the field only after success; an incomplete Close must keep it locked.
   Close and reopen the application between complete hide/open cycles to check
   persistence. Repeat with a temporarily exposed vault and its matching receipt.
8. With the vault closed, disconnect drive power and reconnect. Test ATA must
   still report the exact reduced capacity, and Windows/SCSI must agree. Record
   both results; an accepted command alone is not power-cycle evidence.
9. Open after that reconnect. Native ATA capacity must be temporary and NTFS must
   remain offline. Import/export/verify through SAT even if SCSI stays smaller;
   compare hashes. Close again without another persistent command. Repeat twice.
10. On disposable data only, power-cycle while idle in an open edit session.
    The saved smaller boundary must return; open and verify file integrity again.

## Existing volatile vault migration

Keep the existing vault size and files. In v0.5.2 Open then Close, or use Conceal
HPA with the same size. Require filesystem verification and a persistent command,
not merely an already-active ATA boundary. No formatting or new filesystem creation
may occur. Complete the power-cycle and hash checks above.

## Reconcealment during an open editing session

Use only the disposable drive, with all operations idle. Open HPA files and
confirm the source list. Power-cycle the drive without closing the app, recheck
its number, and attempt a file operation. Require refusal before the file command
starts, current/native sector diagnostics when the HPA has returned, a cleared
list and explicit reopen state. The ATA serial and size stay pinned. Correct the
number if necessary, Open HPA files again, and verify the existing tree/hashes
before retrying the intended operation. No automatic import/rename/delete retry
or storage recreation is permitted. Repeat the guard-refusal check for ZIP export.

## Export all as ZIP

With a disposable HPA editing session open, import nested folders, an empty
folder, empty/text/binary files and a filename containing spaces. Replace one
file and delete another. Select Export all as ZIP with no row selected. Require
ZIP EXPORT PASS, preserved folder structure and empty folders, and SHA-256 matches
for every current exported file. Confirm old versions and deleted entries are
absent. A repetitive text file should compress. Compare the source listing and
verify it afterwards; NTFS must remain offline and the editing session open.
Inspect the destination for an orphaned .partial file or extracted working folder.
Close/conceal and reopen, then repeat the hash comparison. Software coverage does
not replace this physical-drive acceptance check.

## Destruction and automatic extension

1. Record the existing partition offset/size. Destroy & reclaim with the exact
   original vault size. Require explicit zero verification and an accepted
   non-volatile native-capacity command before extension, even if ATA is already
   temporarily exposed. A second non-volatile command can be rejected within one
   power cycle: require offline/no extension, then power-cycle and retry Destroy.
2. Require HPA disabled, current == native, and the NTFS partition extended to
   Windows' supported maximum while preserving its starting offset.
3. Confirm ordinary-file hashes and NTFS health still match. Minor alignment
   slack can remain; success is the verified Windows SizeMax, not a rounded UI
   label showing precisely zero unallocated bytes.
4. A subsequent attempt to open the destroyed vault must reject its metadata.
5. Power-cycle again and require ATA/Windows native capacity to remain restored.

## Refusal and interruption evidence

Record refusals for insufficient shrinkable space, incorrect serial, incorrect
active HPA size, GPT/multiple partitions, encrypted or system volumes. Never
select a system disk for a changing test; exercise those cases in the mocks.

Controlled interruption tests are still outstanding and must use disposable
data. Assess loss of the process or USB connection during shrink, journal/data
write, metadata commit, concealment, zeroing and extension. These operations
are not promised to roll back. Record what survives and the actual recovery steps.

After a failure, inspect `operation-N.json` and `nothingthere-gui.log`.
Re-identify the device; disk numbers can change. If the old vault should still
exist, use Open HPA files with automatic size detection and require verification
before continuing. If zeroing succeeded but extension failed, keep the disk
offline until its layout is reviewed. Do not recreate or resize a surviving
vault merely to clear an error.

Persistent concealment is expected to return after drive power loss, including
when a temporary edit session was open. A process crash without a drive reset
can still leave exposure active. There is no automatic startup recovery.

## Capacity mismatch regression

With a 150 MiB vault on the recorded drive, require approximately 55.75 GiB
in the disk's total capacity, not 55.90 GiB plus approximately 151 MiB unallocated.
Use Disk Management Refresh if only that application's displayed view is stale.
After an accepted persistent setting and a reconnect-required result, reconnect
drive power and retry verification; do not recreate a surviving vault.

If the USB adapter still returns native size through SCSI, or Windows does not
refresh, require a capacity mismatch diagnostic and the disk left offline.
Explorer must not open and the GUI must not claim complete concealment. Retrying
Close & conceal HPA must work with an already-configured active HPA; Open HPA files must
temporarily restore native ATA capacity and access files through SAT even when SCSI
retains the smaller size. If SCSI still reports the wrong size after power reconnection,
record the adapter as unsupported. Software mocks exercise these paths;
the actual adapter behavior still needs an acceptance run.

## Automatic USB cycle acceptance (v0.5.2)

The user has confirmed persistent concealment after manual power reconnection
and ordinary Open/edit/Close without reconnection in v0.5.0. Automatic cycling
is a separate hardware behaviour: the recorded Destroy run accepted a cycle on
hub port 5 but still required actual power loss before SCSI capacity became native.

1. Run Test ATA as Administrator and record the read-only USB mapping result.
   It must identify the selected storage adapter and a single port, without
   resetting it. A missing mapping must retain the manual fallback.
2. On the disposable acceptance drive, first Close after creation must attempt
   automatic cycling only if the persistent command succeeded and ordinary
   capacity verification reports a mismatch. Require at most one cycle.
3. Check other USB peripherals remain connected. The app must never target a
   hub or controller or reset a composite/multi-LUN adapter.
4. Record the returned disk number, Windows UniqueId, ATA serial, native and
   current counts, SCSI capacity and Windows size. A changed number must appear
   in the GUI and be used by every remaining command; do not trust the old slot.
5. Require correct reduced ATA/Windows capacity before online. Verify normal
   file hashes, then Open/export/verify the existing vault again. No recreation,
   formatting or second persistent SET MAX may occur during automatic recovery.
6. During verified destruction, require permanent native restoration before
   any automatic cycle; require native size verification before NTFS extension.
7. A rejected persistent command, failed mapping/cycle, wrong returned serial,
   duplicate identity, unexpected boundary or timeout must stop without a reset
   loop or automatic SET MAX retry. Mapping failure and residual size mismatch
   must retain the manual reconnect path. Exercise wrong devices in mocks only.

## Physical reconnect auto-resume and checkpoint acceptance (v0.5.2)

1. During Destroy, reproduce the accepted-but-ineffective port cycle. Require a
   visible reconnect prompt while the operation is still running. Reconnect drive
   power within 60 seconds, leave the app open, and require automatic continuation
   without a second button click, erase or persistent capacity command.
2. Require ATA serial/Windows identity checks and a corrected disk number if it
   changed. Require native ATA/SCSI/Windows capacity plus a fresh read-only check
   of every erased byte before NTFS extension. Compare normal-file hashes again.
3. Let the wait expire on disposable test data. Require a paused state and a
   matching Native/ReclaimMiB receipt. After reconnection, retry Destroy with the
   original size: it must verify-only and extend, without rewriting the range.
4. Simulate changed erased data, wrong size, identity, boundary and partition
   overlap in mocks only. No resume may erase those changed bytes or extend NTFS.
5. Successful extension must clear ReclaimMiB. A failed extension or timed-out wait
   must retain it. Check that old receipts without the field remain readable.
