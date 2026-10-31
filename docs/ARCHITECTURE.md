# NothingThere v0.5 architecture

```text
Win32 GUI
  |-- disk_workflow.ps1: guard, shrinkability, shrink, expose, destroy, extend
  |       |-- Windows Storage / BitLocker WMI
  |       |-- nothingthere.exe: ATA state, capacity changes, explicit verified zeroing
  |-- nothingthere-store.exe: NTHFS1 file operations
          |-- bounded physical region (default GUI workflow)
          |-- local image file (optional compatibility/testing)
```

`ata_transport.h` shares existing ATA/SAT identity and capacity utilities.
`physical_store.h` opens and guards a final-sector region using disk number,
ATA serial, configured size, native capacity, offline state and partition end.
The disk must be USB, non-system, 512-byte-sector RAW/MBR and within the tested
legacy 28-bit command range. Direct handles are exclusive and scoped to each
file operation; the GUI serialises commands and locks the active target fields.

`SectorImage` retains the existing bounded sector interface. For direct access,
it translates relative sector numbers by the verified base sector, refuses
cross-boundary requests and verifies written sectors. The NTHFS1 format is
unchanged: duplicate superblocks, an append journal, CRCs and append allocation.
Physical writes are flushed/read back, and superblock updates retain backup-first
ordering. The test executable substitutes a bounded file region at compile time;
production binaries have no file-region simulation switch.

The filesystem operates directly in the exposed range. There is no required
local image and no full-vault transfer for ordinary edits. Local-image operations remain available in the CLI for testing/recovery; the
GUI uses direct access exclusively. New text previews are not written to the audit
log; other operation output, paths and metadata are logged.

## Preparation

The PowerShell workflow validates ATA identity and Windows disk identity,
checks native capacity, rejects unsupported layouts, obtains NTFS's minimum
supported size, and calculates an aligned target preserving a 1 MiB safety gap.
`Resize-Partition` resizes the filesystem and partition together. After checking
the result, the disk is taken offline and the backend revalidates boundaries
before direct filesystem initialisation or an explicit image import.

Current automatic resize scope is one healthy, unencrypted, non-active primary
NTFS data partition on MBR. A missing encryption-query provider fails closed.
GPT conversion, formatting, multiple partitions and dynamic layouts are not added.

## Destruction

The workflow exposes native capacity, explicitly writes zeros, flushes and
reads back every byte. Only a successful zero verdict allows NTFS extension.
The partition offset and resulting size are checked. Partial completion is
reported distinctly: erasure may succeed while extension fails. The GUI clears
a destroyed direct session even if later reclamation fails.

## Failure behavior

Each stage rechecks identity; hardware backends independently repeat their own
guards. On a workflow failure the disk is left offline where identity can still
be verified. A completed shrink is retained, not automatically rolled back.
`operation-N.json` records the last workflow stage. It is not an automatically
replayed transaction or a guarantee of recovery after power loss.

Automatic crash/restart reconcealment, general journal repair, reclaiming deleted
blocks, encryption and richer file metadata remain outside this change. The
software test harness does not substitute for physical acceptance testing.

## v0.4.2 interface (historical)

This version had three tabs: Setup & hide, Hidden files, and Evidence & recovery. A static
session status replaces the optional image path/Browse control. GUI file commands
always use the pinned direct disk/size/serial; they cannot fall back to a local
image when no session is open. Successful mutations trigger a serial asynchronous
list update. Normal-volume restoration remains part of Close & hide.

## v0.4.3 interface

Hidden files is the initial tab and contains preparation/creation, opening,
editing, verification and closing. Evidence & recovery is the other tab.
The standalone Inspect & expose action and Setup & hide tab are removed.
Exposure remains an internal step of opening and destruction. Hidden size
uses a numeric edit subclass that also rejects non-digit paste/replacement
messages, while backend range and shrinkability checks remain authoritative.

## v0.4.5 capacity synchronization (historical)

The Close workflow owns verification, temporary HPA creation, offline driver
refresh and Windows cache synchronization, and the gated online transition.
It compares ATA visible capacity, the disk-driver length, Windows Get-Disk Size,
and fresh SCSI READ CAPACITY when available. Refreshing uses driver property
and drive-size updates without a device reset or power cycle. A mismatch or
identity change stops the workflow; post-online disagreement takes it offline
again. GUI close failures invalidate direct editing, pin the target and permit
retrying Close or reopening. An already-active HPA can be refreshed without a
second SET MAX. Manual Bring online uses the same checks. Adapter firmware
that reports native SCSI capacity despite SET MAX is diagnosed, not overridden.

## v0.5.0 persistent lifecycle

The initial/migration Close uses non-volatile SET MAX (V_V=1). Open uses volatile
native restoration; subsequent Close uses a volatile reapplication of the saved
boundary, avoiding repeated non-volatile writes within a power cycle. Native
capacity currently visible is not proof of permanent removal: Destroy zeroes
and verifies the vault, then explicitly sends non-volatile native restoration.
It will not extend NTFS if that command or Windows capacity verification fails.

Atomic hpa-state receipts are bound to ATA serial, Windows UniqueId, native size
and hidden size. They record accepted commands and explicit temporary exposure,
not empirical power-cycle verification or protection against external changes.
Unknown/legacy active boundaries are migrated explicitly. Lost/mismatched records
are never taken as proof of persistence; ambiguous failures leave the disk offline.

Direct real-disk filesystem I/O and destruction now use bounded SAT(16) ATA PIO
commands in aligned chunks of at most 128 sectors, ATA FLUSH CACHE and read-back.
The file-backed test/image path retains ordinary file I/O. This permits editing
after temporary native exposure even if a bridge caches the smaller SCSI size.
Identity, offline state, MBR/RAW, 512-byte sectors, native bounds and partition
gap checks still apply. There is no online raw editing or device reset.

After an accepted persistent setting, a backend Windows/SCSI mismatch produces
a reconnect-required marker and leaves the disk offline. Close retries reuse
the command receipt and check the active ATA boundary before the gated online
transition. The GUI permits correcting a changed disk number while keeping the
serial and size pinned. A hardware power-cycle acceptance run is still required.

## v0.5.1 automatic USB capacity refresh

Only a capacity mismatch (106/107) after an accepted persistent Close or native
removal can trigger Sync-PersistentCapacity. It validates the policy receipt,
offline state, native size and active ATA boundary, and attempts one port cycle.
The native usb_cycle helper maps a disk interface to its PnP USB storage ancestor
and parent hub, rejects composite/multi-disk devices, and finds the exact leaf
port by matching its driver key. It rechecks that mapping before closing the
disk handle and issuing IOCTL_USB_HUB_CYCLE_PORT to that port. It never resets
a hub/controller, uninstalls drivers, or cycles during file edits/partial writes.

Re-identification uses both Windows UniqueId and exact ATA serial. A changed
disk number is returned by reference to the workflow and reported with a
validated marker for the GUI. Returned drives are taken offline before further
verification; ATA, SCSI, driver length and Get-Disk size must agree before the
online/extension gate. Wrong boundaries, ambiguous/missing drives and failures
do not trigger another SET MAX or another USB cycle. Manual reconnect remains
the fallback. Topology and workflow mocks do not establish real port-cycle support.

The read-only --usb-cycle-info diagnostic and Test ATA report whether an exact
port mapping is available. The mutating --cycle-usb command additionally requires
exact confirmation and offline/serial/capacity checks. Windows 8+ Administrator
support is documented by Microsoft; adapter and hub behaviour needs acceptance.

## v0.5.2 physical reconnect and resumable reclamation

The project adapter accepted the software port cycle during Destroy, but its
SCSI capacity remained restricted until physical power loss. Sync-WithReconnectWait
therefore optionally enters a bounded 60-second wait after the automatic attempt
fails. It shares identity/boundary/capacity verification with automatic rediscovery;
it never repeats USB resets, erasure or SET MAX during that wait. GUI workflows
enable it. A worker message recognizes the dedicated wait marker and displays
the instruction while the process is running, without streaming file previews.

The version-1 receipt gains optional ReclaimMiB after erasure and permanent native
restoration. A pending Native receipt binds a resume to the original size, serial,
Windows identity and native size. Resume does not rewrite sectors: the backend's
verify-only zero path checks the entire bounded range. The same fresh read-only
proof gates extension after successful reconnect. Any mismatch or nonzero byte
refuses extension. The checkpoint clears only after verified NTFS reclamation;
an expired wait or failed extension retains it for explicit retry. Older receipts
remain compatible but do not imply a verified erase. This is a targeted checkpoint,
not a general rollback/crash-repair system.

## v0.5.4 automatic vault size detection

Open ignores the requested creation size. It derives a whole-MiB size from ATA
native minus current capacity, cross-checking an existing Hidden receipt. If
native capacity is already exposed, a receipt validated against ATA serial,
Windows UniqueId and native capacity supplies a candidate. Missing/conflicting
bounds are refused before changing the disk; unallocated partition space is never
used to guess a vault location. ATA state is rechecked before exposure and after
filesystem verification. NTHFS1 superblocks, journal bounds and live content CRCs
must verify within that exact region before the workflow emits NTH_VAULT_SIZE_MIB.

The GUI accepts one bounded size marker only from a successful Open workflow at
its first stage. It updates the field and pins the editing session to that size
before listing files. List/preview output cannot retarget the session. Existing
busy/direct/Close-pending guards keep the field disabled until successful Close;
a failed Close retains the lock. Workflow mocks cover active/temporarily exposed
detection, incorrect inputs, invalid receipts, boundary changes and verification
failure. Hidden Win32 controls test session locking and marker isolation without
launching child processes or accessing physical disks.

## v0.5.6 HPA interface terminology

Interface labels, dialogs, help, workflow stages and backend diagnostics use HPA
files/storage terminology. Verification refers to stored files and their
filesystem; concealment refers to the ATA capacity restriction. The top size
field is labelled HPA size. Internal identifiers, protocol markers, receipts
and the NTHFS1 format are unchanged. The GUI formats the two legacy vault-named
workflow markers as readable HPA messages only for console display; parsing and
audit diagnostics retain the originals. Preview contents and user paths are
never rewritten. GUI tests cover this display/data separation.

## v0.5.9 compressed tree export

Export all as ZIP uses the active session's pinned disk, ATA serial and size.
The GUI runs export_zip.ps1 with its normal busy-operation guards and a ZIP save
dialog. No selected row or staging directory of extracted files is required.

The helper launches the existing filesystem backend's private export-stream
command with redirected binary stdout and asynchronously drained diagnostics.
Store::Open still enforces the bounded offline source and validates the journal.
ExportStream walks only live nodes, CRC-checks each live file, and sends little-
endian framed metadata and data while retaining the exclusive source handle.
ATA diagnostics go to stderr so they cannot contaminate the stream. Directory
entries include trailing slashes, preserving empty folders. Entry timestamps and
UTF-8/legacy Windows name decoding match the stored nodes and GUI respectively.

The helper streams into .NET ZipArchive with Optimal compression. It accepts
only relative, non-traversing entry paths and requires the final stream marker,
EOF and successful backend exit before completing the archive. A compressed
CreateNew staging file is flushed and atomically moved/replaced at the chosen
destination. Errors remove only that owned staging file and preserve a previous
destination. Source-image replacement is explicitly refused. Source filesystem
writes, capacity changes, extracted working directories and raw journal exports
are not part of this operation. Reads retain the existing per-file memory usage.

ZIP integration tests compare hashes and hierarchy, exercise empty folders/files,
Unicode and spaces, prove real compression and current-version selection, and
check source immutability, corruption refusal and destination/staging cleanup.

## v0.5.10 interrupted direct sessions

OpenVaultRegion reports individual identity, capacity and layout guard failures
with a dedicated invalid-session marker. A current/native mismatch includes the
actual sector counts and a reopen instruction. No opening guard changes capacity
or filesystem data. This diagnoses a hidden boundary that returns after an open
session without silently exposing it or replaying a failed file mutation.

Task metadata explicitly identifies direct store and ZIP requests. An opening
failure (store exit 2) or guarded source refusal invalidates only these requests;
successful previews and unrelated diagnostics cannot forge a source failure.
The UI clears its stale list, retains the pinned ATA serial and size, permits disk
number correction and enables explicit Open/Close recovery. Busy completion does
not release the stale size lock. Verified reopen/Close clears that state, while
normal command errors keep their existing behaviour. Internal failure markers
are formatted only on failed direct-source tasks, preserving preview text.

The physical-session test intercepts every device-facing call while exercising
the actual opening guard. GUI tests cover stale state, changed disk number on
reopen, ZIP wrapper failure, identity pinning and protocol/content separation.
