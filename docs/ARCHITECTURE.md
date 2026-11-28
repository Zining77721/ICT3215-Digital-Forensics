# NothingThere architecture

## Components

| Component | Responsibility |
| --- | --- |
| `src/nothingthere_gui.cpp` | Win32 interface, disk selection, folder tree, file actions and serial asynchronous task execution |
| `disk_workflow.ps1` | Disk/layout validation, NTFS sizing, preparation, opening, concealment, reconnect handling and reclamation |
| `src/ata_reader_test.cpp` | `bin/nothingthere-ata.exe` handles ATA identity and capacity operations, capacity refresh, USB mapping and cycling, and verified zeroing |
| `src/nothingthere_store.cpp` | `bin/nothingthere-store.exe` handles the NTHFS1/NTHFS3 filesystem, authenticated encryption and sector allocation |
| `src/store_crypto.h` | Windows CNG PBKDF2, AES-256-GCM, HMAC-SHA256 and secure-memory helpers |
| `src/physical_store.h` | Exclusive physical-region opening and independent source/boundary guards |
| `src/ata_transport.h` | ATA/SAT identity, capacity, sector transfer and cache flushing |
| `src/capacity_refresh.h` | Windows/driver/SCSI capacity refresh and verification |
| `src/usb_cycle.h` | Selected-adapter port mapping, validation and cycling |
| `src/numeric_edit.h` | Numeric HPA-size input validation |
| `export_zip.ps1` | Verified snapshot streaming into a header-encrypted private 7z archive |

The GUI delegates disk workflows to PowerShell and file operations to the native
filesystem backend. The filesystem's bounded sector interface supports physical
regions and file-backed images used by software tests.

## Physical storage boundary

Each file operation opens the disk exclusively and revalidates its ATA serial,
native capacity, offline state and partition layout. The physical path requires
a non-system USB disk, 512-byte logical sectors, RAW/MBR layout, HPA support and
native capacity within the supported 28-bit ATA address range (at most 128 GiB).

For a reserved size in whole MiB:

```text
reserved sectors = size MiB * 2048
base sector      = native sectors - reserved sectors
physical sector  = base sector + filesystem-relative sector
```

The reserved range must fit entirely beyond the partition end, preserving a
1 MiB gap when a partition exists. Transfers that reach outside the range are
refused. ATA/SAT sector writes are flushed and read back. Direct handles are
scoped to one operation, and the GUI serialises access to the pinned target.

## Disk preparation

The workflow matches Windows and ATA identity, validates native capacity and
checks the layout before changing disk state. Automatic resizing supports one
healthy, unencrypted, non-active primary NTFS data partition on MBR. The Windows
Storage and BitLocker providers supply shrinkability and encryption information.

The workflow computes an aligned target with a 1 MiB safety gap and calls
`Resize-Partition` to resize the partition and filesystem together. It verifies
the result, takes the disk offline and rechecks the boundary before initialising
the encrypted NTHFS3 filesystem. The backend protects an existing filesystem against reinitialisation.
RAW disks supply an unformatted normal area and a bounded reserved region.

## NTHFS3 encryption

Physical vault creation validates a 12–128 character printable ASCII password before preparation and writes format version 3. Windows
CNG derives a 256-bit key with PBKDF2-HMAC-SHA256, a random 128-bit salt and
600,000 iterations. Its cryptographic header stores the salt, iteration count, password verifier nonce and tag, and metadata HMAC. The password and derived key are absent from the on-disk format.

Each file is encrypted independently with AES-256-GCM and a random 96-bit nonce.
Its logical size and CRC are authenticated as associated data, and its nonce and
128-bit tag are stored in the metadata node. The metadata snapshot remains
readable but is authenticated with HMAC-SHA256. Consequently raw acquisition can
identify the format and enumerate paths/sizes, but cannot recover file contents
or forge accepted data without the password. This is content confidentiality and
integrity, not metadata encryption or plausible deniability.

The GUI sends the password over redirected standard input. Direct store commands
use a length-framed binary prefix so file-edit payloads cannot be confused with
the password. Workflow PowerShell processes pass the secret to their immediate
native child in a process-scoped environment entry and restore the parent value
immediately afterward. Passwords are excluded from command lines and audit logs.

## NTHFS1/NTHFS3 format and allocation

NTHFS1 v2 and encrypted NTHFS3 use 512-byte sectors:

| Region | Contents |
| --- | --- |
| Sector 0 | Primary CRC-protected superblock |
| Sector 1 | Backup CRC-protected superblock |
| Sectors 2 onward | Allocated file extents, external metadata blocks and free ranges |

A superblock contains the format identifier, sector count, generation and a
snapshot root. The root records snapshot length, CRC and its first metadata
sector. NTHFS1 v2 fits 436 snapshot bytes inline. NTHFS3 fits 348 because its cryptographic header occupies 88 bytes. Larger snapshots
use linked metadata blocks containing an 8-byte next-sector pointer and 504
payload bytes per sector.

Each node records its type, full path, logical size, timestamp, content CRC and
file extents; NTHFS3 also records its nonce and authentication tag. Opening validates the snapshot CRC, HMAC when encrypted, chain termination, path
hierarchy, extent lengths, allocation bounds and overlaps. The sector allocator
derives free ranges from the committed live data and metadata. A file can span
multiple ranges, so separated holes remain usable.

### Transaction publication

1. Validate every requested source and destination, including the complete batch,
   replacement rules and metadata requirements.
2. Plan new data and metadata allocations in free ranges while protecting the
   committed snapshot. Read all import sources before starting writes.
3. Reserve enough free sectors for a following metadata transaction. This keeps
   deletion possible when the remaining data capacity is filled.
4. Repair any stale or invalid root slot using the selected snapshot before
   reusing space that a different root might reference. Preserve the sole valid
   root throughout repair.
5. Write new file data, flush it and verify its contents. Write and flush the new
   metadata snapshot into its planned locations.
6. Publish the new generation in the backup superblock, then the primary, flushing
   and verifying each root. All files in a batch share this commit.
7. Adopt the new snapshot. Replaced/deleted data and superseded metadata become
   reusable for subsequent operations.

Small snapshots are published inline through the root writes. Data replacements
need temporary free space for the complete replacement while the committed data
remains protected. Releasing sectors changes allocation ownership; it does not
securely erase the bytes.

Opening selects the newest valid snapshot, including fallback when a candidate's
metadata is invalid. A failed write, flush or read-back poisons that writer instance
until reopening. A root may already have committed when a later I/O reports an
error, so the caller must inspect the recovered state before retrying a mutation.
Recovery depends on ordered writes and honest device flush completion; physical
interruption behaviour requires hardware acceptance.

### Format compatibility

Existing unencrypted NTHFS1 v1/v2 physical vaults accept explicit legacy access with a blank password. New physical vaults use NTHFS3. Opening a legacy vault preserves its plaintext status. Read-only opening preserves the
source. A successful edit of a v1 store checks its live data and publishes v2
metadata before its allocation can be reused. Upgraded stores require a
format-v2-capable backend.

An inline snapshot can upgrade a full store with a small directory. A full v1
store with larger metadata may lack safe staging space; that edit is refused.
Such a store needs a verified export and explicit rebuild to change format.
The application preserves its readable contents when an upgrade cannot fit.

## File interface and task state

The interface has **HPA Storage** and **Disk Tools** tabs. Disk detection populates
a dropdown containing physical-disk identity and capacity information. The HPA-size
field validates digit input; backend range/layout checks remain authoritative.

The file list stores a complete namespace snapshot independently of visible rows.
Rows carry stable full-path identities and display names, indentation, type and
logical byte totals. Folder arrows alone toggle expansion. Expansions survive
refreshes and are remapped after folder renames/moves; closing a session clears them.
Collapsed descendants participate in collision checks and naming decisions.

Folder creation and picker-based import use the selected folder, selected file's
parent or root. Creation picks the first free `New Folder` suffix and preserves
selection. Explorer drops target the folder row under the event position or root
on empty space. Native Windows label editing handles renames. Internal dragging
provides folder targeting, edge scrolling and explicit cancellation.

A worker executes one task at a time. Busy state blocks conflicting actions;
successful mutations trigger a serial file-list refresh. The active disk identity,
ATA serial and reserved size stay pinned during editing and incomplete Close.
User preview text and path diagnostics are kept separate from workflow markers.

### Source and write failures

The physical source guard adds `NTH_SESSION_NEEDS_OPEN` when Windows reports the
USB data disk online or ATA reports the session's original concealed boundary.
The GUI can then run a guarded Open once before submitting the pending operation
again. Open checks the pinned serial, Windows identity, native capacity and
reserved size and verifies the store. Other invalid-session refusals, failed
verification and a second refusal end the session and require manual reopening.

An exact-line `NTH_STORE_REOPEN_REQUIRED` marker on a failed mutation reports an
uncertain commit. The GUI clears stale rows and asks the user to reopen and inspect
the stored result before retrying. The disk may still be exposed. Successful
preview text and ordinary validation/capacity refusals do not trigger this state.

## Persistent HPA lifecycle

Opening uses a temporary native-capacity override while preserving the saved
power-on HPA boundary. NTFS remains offline, and filesystem access uses the
verified ATA region even when the adapter caches a smaller SCSI capacity.

Closing verifies the filesystem and uses the saved policy/active boundary to
establish or reapply concealment. Persistent changes can be restricted to one
per drive power cycle. An accepted command is recorded, while power-cycle
survival remains a hardware test result.

Atomic `hpa-state-*.json` receipts bind policy to ATA serial, Windows identity,
native size and hidden size. They record Hidden/Native mode, temporary exposure
and pending `ReclaimMiB`. Missing or mismatching evidence cannot establish a
saved boundary or authorise resumed reclamation. Other tools changing HPA state
can invalidate these assumptions.

### Unlock attempts and recovery

An optional local policy tracks failed passwords across restarts of this installation. New policies specify a threshold, counting window and lock duration. A successful unlock resets the count. A blank threshold leaves retries unlimited. Raw acquisition and offline password guesses fall outside this policy.

Open saves an identity-bound size hint before exposing capacity. A failed unlock can therefore be retried against the same reservation. The hint alone cannot authorize erasure. If restoration fails, the GUI keeps the recovery session available for Close.

## Capacity refresh and reconnect

Before an online transition, capacity checks compare ATA visible bytes, driver
length, Windows Storage size and fresh SCSI READ CAPACITY when available. Driver
property/size updates and a Windows Storage cache refresh attempt synchronisation.
The workflow checks capacity again after bringing NTFS online.

After an accepted persistent command, a remaining mismatch can trigger one
selected-adapter USB port cycle. Mapping follows the physical disk's storage
ancestor and exact hub driver key. System, composite, hub, multi-LUN and ambiguous
mappings are refused. The expected ATA identity/capacity must match, and open disk
handles are released before cycling.

The returned device is matched by Windows identity and ATA serial. A changed disk
number is propagated through subsequent commands. Capacity agreement gates online
or extension work. Wrong boundaries and rejected persistent commands are not
repaired through automatic SET MAX retries.

With `-WaitForReconnect`, the workflow sends a live reconnect message, waits up
to 60 seconds and resumes when physical power reconnection produces a verified
device. The GUI keeps the instruction visible while waiting. Timeout reports a
paused result. CLI callers choose the switch explicitly; the GUI supplies it for
Close, Destroy and the tripwire erasure workflow.

## Destruction and resumable reclamation

Destroy verifies identity and layout, takes the disk offline, exposes native
capacity and explicitly writes zeros across the reserved range. It flushes and
reads every byte back. Permanent native restoration must be accepted and capacity
must verify before NTFS is extended to Windows' supported maximum. Partition
starting offset and resulting size are checked; RAW space remains unformatted.

After verified zeroing and accepted permanent removal, `ReclaimMiB` records the
pending extension range. A retry with matching identity/size performs a complete
read-only zero check before extension. Changed data, capacity or layout refuses
resume. Successful extension clears the checkpoint. A failed wipe cannot authorise
extension. `operation-N.json` records diagnostic stages independently of this
receipt-based recovery policy.

## Private 7z export

`ExportStream` holds the filesystem source exclusively, walks its live nodes and
CRC-checks each file. It sends framed metadata/data through a binary pipe using
`NTHZIP1` and a required completion marker. ATA diagnostics use stderr so they do
not contaminate the stream.

`export_zip.ps1` drains diagnostics, decodes stored names and checks relative paths.
SharpZipLib creates a WinZip AES-256 inner archive while each verified file streams
through memory. The bundled 7-Zip writer then encrypts that entire archive inside a
7z AES-256 container with header encryption enabled. Consequently neither original
paths nor contents are available before the outer password is supplied. No plaintext
file staging directory is created. The helper requires the complete source stream,
successful backend exit and successful outer writer before atomic publication.
Failure removes owned staging data and preserves an existing output. The source
remains open for an ordinary snapshot. An armed entry is an exception: the backend suppresses its payload and signals pending erasure. A GUI export can consequently erase the entire vault. Older timed entries have the same destructive behavior. Listing and verification do not trigger it.

## Verification and operational limits

Software coverage includes image-backed filesystem integration, CRC/hash checks,
bounded-region canaries, allocator reuse, full-store deletion, metadata reserves,
format compatibility, batch publication and injected failure/torn-write sweeps.
GUI tests use hidden controls. Hardware-facing tests intercept device calls;
workflow tests mock Windows Storage, ATA state and USB reconnection.

These tests establish software behaviour under the simulated conditions. Actual
ATA commands, NTFS shrink/extension, adapter capacity refresh, persistent settings
and device interruption require the [hardware acceptance checklist](HARDWARE_TEST.md).

A workflow failure leaves the disk offline where identity can still be verified.
Completed partition shrinking is not automatically rolled back. File-transaction
recovery does not provide automatic HPA reconcealment after an application crash.
NTHFS3 file contents and private 7z exports are encrypted. Legacy NTHFS1 payloads remain plaintext. Individual exported copies
remain plaintext, and source files, application memory or host artefacts can still
leave traces outside the HPA.
