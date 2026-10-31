# NothingThere v0.5 - persistent HPA storage

Version 0.5 adds expandable folders with recursive byte totals, native inline
renaming, selection-based file actions and batch drag-and-drop imports.

This build replaces volatile concealment with a saved non-volatile HPA boundary,
temporary ATA exposure for editing, and explicit permanent removal during destruction.
Existing NTHFS1 vaults remain compatible. The append-only filesystem and basic
file-management features are retained.

## Build and launch

From this directory in PowerShell:

```powershell
.\build.ps1 -IncludeTests
.\tests\run_tests.ps1
.\NothingThereApp-v0.5.exe
```

The build needs Visual Studio C++ tools and the Windows SDK. It produces a
self-contained C++ runtime build in this directory; keep `NothingThereApp-v0.5.exe`,
`nothingthere.exe`, `nothingthere-store.exe`, `disk_workflow.ps1` and `export_zip.ps1` together.
The current application launcher is `NothingThereApp-v0.5.exe`; obsolete builds are removed.
Sources are in `src/`, while compiled tests go in `tests/bin/`.
Generated `hpa-state-*.json` receipts stay alongside the application.
The GUI requires Administrator access. Resizing requires Windows Storage
PowerShell and the BitLocker WMI provider used to reject encrypted volumes.
The child Windows PowerShell process uses `RemoteSigned` for the bundled local
script only; no saved machine/user execution policy is changed. Group Policy
restrictions still apply.

## Project layout

- Repository root: application launcher, backend executables, PowerShell helpers, build script and runtime records.
- `src/`: C++ sources, headers and Windows resource file.
- `assets/`: application icons.
- `docs/`: architecture, hardware acceptance checklist and historical reference.
- `tests/`: test sources and runners; compiled tests go in `tests/bin/`.
- `df_proposal.pdf`: project proposal.

The default build writes the application into the repository root. Use
`-OutputDirectory` for another application output folder and `-TestOutputDirectory`
for another compiled test folder. The test runner accepts the corresponding
`-BinaryDirectory` and `-TestBinaryDirectory` overrides.

## Supported first-use workflow

Use a disposable USB-connected SATA drive supported by the existing ATA path.
Hardware limits remain: 512-byte logical sectors, native capacity at most
128 GiB, HPA capability and credible legacy ATA capacity queries.
Automatic resizing supports a single healthy, unencrypted, non-active primary
NTFS partition on an MBR disk. GPT, dynamic, multi-partition, boot/system and
encrypted layouts are refused. RAW disks can hold a vault, but this build does
not create or format a normal Windows volume on them.

1. **Detect disks**, select a drive from the disk dropdown, then **Test ATA**. The
   dropdown shows each drive's number, connection type, capacity, model and
   reported serial. No drive is selected automatically on the first scan. Check
   the model, capacity and serial; the ATA serial fills automatically.
2. Enter **HPA size** in whole MiB. Under **Disk Tools**, select
   **Plan / shrink check**. It queries Windows' minimum supported NTFS size
   and reports the proposed size. Planning requires the disk online with
   native capacity exposed; it never resizes the partition. HPA size accepts
   digits only, including pasted input. Empty/zero/out-of-range values are
   still rejected by the workflow before any disk changes.
3. On **HPA Storage**, select **Prepare HPA storage** and confirm the changes. The app
   shrinks NTFS and its partition only if necessary, preserving a 1 MiB gap.
   It verifies the size, takes the drive offline, rechecks the boundary and
   initialises NTHFS1 directly in the final sectors. It refuses to reinitialise
   an existing NTHFS1 vault.
4. Under **HPA Storage**, import, preview, export, rename or delete. Source
   files should be on the computer because the external normal volume is
   offline. Successful edits are written immediately; there is no unsaved copy.
   The file list refreshes automatically after creation, import/replacement,
   folder creation, rename and deletion; there is no Refresh button.
   The **Name** column shows a folder tree with indented children and short names.
   Opening HPA files initially shows only root entries, with folders collapsed.
   Only clicking a folder's arrow expands or collapses it. Clicking its name
   selects it; double-clicking starts renaming. Expansion is retained during edits,
   including folder renames and moves, and resets when the session closes.
   Importing or moving into a collapsed folder leaves it collapsed.
   Each folder's **Bytes** value totals its files recursively, including files in
   collapsed subfolders. Empty folders show zero; file rows show their own sizes.
   File actions still use the full stored path, including for collapsed contents.
   **Create folder** makes **New Folder**, then **New Folder (2)**, **New Folder (3)**,
   and so on if the name is occupied. With no selection, it creates the folder at
   the root. Selecting a folder creates it inside that folder; selecting a file
   creates it in the file's parent folder. Numbering is local to that destination
   and skips names occupied by either files or folders.
   **Import file** opens the file picker and imports the chosen file using its
   original filename and the same selection rules for its destination. Select the
   destination before clicking Import file. Cancelling the picker imports nothing.
   An existing file requires replacement confirmation;
   a folder with that name is refused. Creating folders keeps the current selection,
   so consecutive clicks create numbered siblings in the same destination.
   Click empty list space to clear the selection when you want to create or import
   at the root.
   You can also drop one or more files of any type from File Explorer onto the file list.
   Drop onto a folder row (in any column) to import inside that folder, or onto
   empty list space to import at the root, using the original filename. File rows
   and the column header are not drop targets. Existing destination files require
   replacement confirmation. Every replacement decision finishes before importing;
   cancelling one cancels the entire batch. The backend checks the combined space
   required for every file, including metadata and sector padding, before writing.
   If the batch does not fit, none are imported. Duplicate destination names,
   missing sources and directories are refused for the entire batch. Drops require
   an open, idle editing session. Hardware I/O failures during writing can still
   interrupt an import; the capacity check does not provide crash-atomic batch writes.
   Double-click a file or folder row, or select it and click **Rename**, to rename
   it in the native Windows editor.
   Edit just the name,
   then press Enter to save or Escape to cancel; its parent folder stays the same.
   A folder rename also updates the paths of its contents. Existing destination
   names are refused, and the list updates only after the rename succeeds.
   Drag an existing file or folder within the list onto a folder row to move it
   inside, or onto empty space to move it to the root. Internal moves work for
   every stored file type and keep the original name; folder contents move with
   their folder. The target folder highlights while dragging, and hovering at
   the list's top/bottom scrolls it. Escape, right-click or dropping outside the
   list cancels. Existing destinations and moving a folder into itself or its
   descendants are refused; dropping into the current parent makes no change.
   **Export copy** exports the selected file. **Export all as ZIP** asks for a
   destination and exports all current files and directories, including empty
   directories and empty files, into one compressed archive with the same folder
   structure. It needs no selected row and keeps the HPA editing session open.
5. Select **Close & conceal HPA**. The app
   verifies the filesystem, saves a persistent HPA, refreshes the disk driver
   and Windows disk cache, then compares ATA, fresh USB/SCSI capacity (when
   supported), and Windows' physical disk size. NTFS is brought online only
   after agreement, with another check after the online transition.
   If capacity remains stale, the app attempts one targeted USB port cycle and
   resumes verification automatically. If that fails, the GUI immediately displays
   **Reconnect drive power now** and waits up to 60 seconds. Disconnect and reconnect
   drive power while leaving the app running; it re-identifies the device and
   finishes automatically. If the wait expires, re-detect its number and retry.
   Leave the original size and serial unchanged.
6. Later, **Open HPA files** detects the size from the active ATA HPA boundary,
   verifies the filesystem and fills **HPA size** automatically. The field stays
   locked through editing and any incomplete Close; it unlocks after successful
   **Close & conceal HPA**. Its prior value can be blank or different. No local `.nth`
   is created or required. If native capacity is already exposed, Open uses the
   matching saved vault receipt and still verifies the filesystem. Without either
   an active boundary or a matching receipt, it refuses to guess a size.

For a 512 MiB request on a full-size D: partition, preparation calculates a
smaller NTFS size leaving at least 513 MiB at the end, subject to Windows'
actual shrink limit. Unmovable data can prevent a request even when Explorer
reports enough free bytes. The app reports that refusal.

## Interrupted editing sessions

If a drive resets/reconnects or another application conceals it during editing,
the saved power-on HPA boundary can be active again. File access then refuses
before its command starts. The app ends the stale editing session, clears its
file list and allows Open HPA files again. It retains the original ATA serial
and size; Detect disks can help correct a changed disk number. Reopen and retry
the requested file operation. Do not prepare/recreate storage to clear this error.
No file operation is automatically repeated after a refusal. Close & conceal HPA
is also available to verify concealment; a verified reopen or close clears the
stale-session state. Refusal messages distinguish a capacity mismatch from an
unavailable native maximum, unsupported drive, identity change or invalid layout.

## Exporting all HPA files

With HPA files open, select **Export all as ZIP**, choose a destination on an
available normal volume and wait for **ZIP EXPORT PASS**. The archive contains
the live filesystem tree, without an extra enclosing folder, deleted files or
superseded journal versions. File contents are CRC-32 checked before inclusion;
timestamps are retained within ZIP's supported date range. Existing single-file
export remains available.

The native backend holds the source exclusively and reads it without filesystem
writes. A framed binary pipe feeds Windows PowerShell and .NET ZipArchive using
Deflate compression. No extracted working folder is created. Only a temporary
compressed archive is staged beside the destination, then published after the
backend and archive close successfully. A failed export removes that staging
archive and preserves an existing destination. Files are read one at a time using
the same in-memory integrity-checking path as single-file export. The archive is
a normal ZIP copy and does not include HPA concealment settings or raw journal data.

For an existing image in a software test/recovery session:

```powershell
.\export_zip.ps1 -ImagePath .\example.nth -OutputPath .\contents.zip
```

## Persistent lifecycle and migration

The first Close sends SET MAX ADDRESS with the persistence bit set. An active
legacy HPA is not assumed persistent: the app temporarily exposes it, verifies the
existing filesystem, and explicitly configures persistent concealment. No new
vault creation or formatting is needed. Open detects the active hidden size.

An `hpa-state-<serial hash>.json` receipt records the drive's ATA serial,
Windows identity, native size, hidden size, accepted persistent mode and whether
this app temporarily exposed it. Receipts are atomically replaced and must stay
with this app directory. They do not contain file data and are not evidence
that firmware will honor the command after power loss. If a receipt is missing,
the app requires a persistent command again; if it mismatches identity it refuses.
Keep other tools from changing HPA settings behind these receipts. A missing
closed boundary is diagnosed and never silently treated as persistent.

Opening uses a volatile native-capacity override, preserving the saved smaller
power-on boundary. It keeps NTFS offline and uses bounded ATA/SAT sector reads,
writes, FLUSH CACHE and read-back verification. It can therefore edit the vault
even if the bridge's SCSI capacity remains at its smaller startup value.
Closing a known exposed session reapplies the smaller active boundary without
rewriting the non-volatile setting. Drives may reject additional non-volatile
changes within a power cycle; failures never fall back to a volatile-only result.

The persistent boundary is expected to return on power loss even if the drive
was temporarily open. Verify this on the project hardware. No automatic process
crash recovery is added: a crash without a drive reset may leave it exposed.

ATA behaviour: [T13 ATA/ATAPI draft, HPA and SET MAX](https://www.seagate.com/support/disc/manuals/ata/d1153r17.pdf),
[temporary exposure of an established HPA](https://atola.com/products/insight/manual/lifting-hpa-dco.html).

## Automatic USB refresh (introduced in v0.5.1)

After a persistent command is accepted, Close and Destroy first try the ordinary
driver/cache refresh. A capacity mismatch now triggers one automatic
[USB hub port-cycle request](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/usbioctl/ni-usbioctl-ioctl_usb_hub_cycle_port).
It targets only the port of the selected storage adapter; no hub or host-controller
reset is sent. The native helper requires a non-system offline USB drive, matching
ATA serial and expected active capacity. It maps the physical disk interface to
its PnP storage ancestor, checks for exactly one descendant disk, and finds the
hub port by its exact driver registry key. Composite devices, hubs, multi-LUN
adapters and ambiguous mappings are refused. Open disk handles are released
before the cycle. No drivers are installed, removed, disabled or replaced.

The workflow waits for the drive to return, matching Windows identity and ATA
serial rather than trusting the old disk number. It updates the number shown in
the GUI, takes the verified returned drive offline if needed, then compares ATA,
SCSI and Windows capacity again. Only agreement permits bringing NTFS online or
extending it after destruction. A returned wrong ATA boundary is never repaired
by automatically reissuing SET MAX. At most one cycle is attempted per workflow.

This is used only for stale capacity after an accepted persistent Close/removal;
routine editing needs no port cycle. A rejected persistent command does not
qualify. If mapping/cycling fails, the disk does not return, or capacity remains
wrong, the existing manual power-disconnection/reconnection guidance remains.
The host hub, adapter firmware and driver must support this request; software
tests and a successful mapping do not establish physical cycle success.

Test ATA prints whether a safe port mapping is available, without cycling it.
The CLI `--usb-cycle-info --disk N --serial SERIAL --expected-bytes BYTES` is
also read-only. `--cycle-usb` with the same arguments additionally requires exact
`CYCLE USB PHYSICALDRIVEN` confirmation; normal GUI workflows supply it after
their own persistent-state/offline checks. Both queries need Administrator access.

## Windows capacity verification

A successful ATA SET MAX alone no longer counts as complete concealment.
Close & conceal HPA uses a guarded workflow to refresh drive-size information and disk
properties without unplugging or resetting the device, then refreshes the
Windows Storage cache. Both the disk-driver length and Get-Disk Size must match
ATA visible capacity. A fresh SCSI READ CAPACITY query also detects an adapter
that still reports native capacity; IOCTL_STORAGE_READ_CAPACITY alone would
only return information cached at initialisation.

For the recorded 150 MiB vault on the 60 GB test disk, Windows should report
116,924,208 sectors * 512 = 59,865,194,496 bytes (about 55.75 GiB), rather than
its native 60,022,480,896 bytes (55.90 GiB). Only the small safety/alignment gap
should remain unallocated. If Disk Management itself has a stale display after
a successful capacity check, use its Refresh action.

## Reconnect and reclamation resume (v0.5.2)

On the recorded SSK/JMicron 152D:576B adapter, Windows accepted the USB port
cycle during destruction, but SCSI capacity remained smaller until an actual
power disconnection/reconnection. Port-cycle acceptance alone is not a capacity
refresh success. No further hardware-only workaround is claimed.

The GUI now passes `-WaitForReconnect` for Close and Destroy. After automatic
refresh fails with a capacity mismatch, it displays a live reconnect instruction,
beeps once and waits up to 60 seconds. Leave the app open and physically reconnect
the drive: the same workflow re-identifies it by Windows identity and ATA serial,
corrects a changed disk number and resumes when capacity verifies. There is no
second Destroy click during this wait. CLI workflows opt in with the same switch;
without it they stop and retain the explicit reconnect/retry behaviour.

After verified erasure and accepted permanent native restoration, the Native
receipt stores `ReclaimMiB` until extension completes. If waiting expires, a
future Destroy with that original size resumes reclamation without another erase
or persistent SET MAX. It runs `--verify-zero-hpa`, which reads every selected
byte and makes no writes. Wrong identity/size, a returned HPA, overlapping
partitions or any changed/nonzero byte prevents extension. A fresh zero check
also gates extension after a reconnect within the original operation. Successful
extension clears the pending checkpoint. Old receipts without this field remain
readable, but cannot prove a prior erase for the no-rewrite resume path.

Native stderr is captured into the diagnostic result so polling does not print
the same capacity error repeatedly. The first failure remains visible. The live
reconnect banner is sent while the child process is still running; after a
timeout the GUI explicitly reports paused reclamation rather than still waiting.

## Capacity mismatch fallback

If a persistent command was accepted but capacity views disagree, the workflow
attempts the automatic USB refresh described above. If it cannot verify success,
it leaves the verified device offline and reports **Reconnect required**. Disconnect
drive power, reconnect, re-detect the number and retry the same operation.
An already-configured, active boundary is verified without another SET MAX.
No firmware flash or broad hub/controller reset is performed. If the app
was restarted, select the drive and original size, then use **Conceal HPA** in
Disk Tools, or Open and Close the vault. An adapter that still reports
the wrong capacity after a reconnect remains unsupported; no success is claimed.

The backend exposes `--refresh-capacity --disk N --serial SERIAL` for offline
refresh/verification, and Test ATA now prints Windows and SCSI capacity too.
The ordinary Bring online recovery control uses the same capacity checks.
Opening uses ATA capacity and bounded SAT I/O while offline. Destruction refreshes
and verifies Windows native capacity only after permanent removal. Physical
adapter acceptance is still required.

Refresh mechanisms: [IOCTL_DISK_UPDATE_DRIVE_SIZE](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntdddisk/ni-ntdddisk-ioctl_disk_update_drive_size),
[IOCTL_DISK_UPDATE_PROPERTIES](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-ioctl_disk_update_properties),
and [Update-Disk](https://learn.microsoft.com/en-us/powershell/module/storage/update-disk).

## Destroy and reclaim

**Disk Tools -> Destroy & reclaim** is one confirmed workflow:

1. Match the active HPA size when one exists; verify identity and take the disk offline.
2. Expose and verify native capacity.
3. Write explicit zeros across the selected final range, flush, and read back
   every byte to verify zeroing.
4. Explicitly remove the saved HPA with a non-volatile native-capacity command,
   even if temporary exposure already makes native capacity visible. If the
   drive rejects another persistent change, power-cycle and retry destruction;
   no extension occurs. An adapter retaining the smaller size can similarly
   require physical reconnection after successful persistent removal; the GUI
   waits and resumes automatically, or retains a checkpoint on timeout.
5. Only after zeroing, persistent removal and Windows capacity verification,
   bring the disk online and use Windows'
   maximum supported partition size to extend the existing NTFS volume.
6. Verify the partition's new offset/size. A RAW disk has no NTFS to extend;
   its native capacity is simply available.

A failed wipe never triggers extension. If extension fails after zeroing, the
console says erasure succeeded but reclamation failed. Where identity can still
be verified, failures leave the disk offline. A successful shrink is not
rolled back after a later failure. `operation-N.json` records workflow stages;
it is diagnostic data, not an automatic recovery instruction.

## Direct storage and remaining limits

Each file operation exclusively opens the offline disk, rechecks the ATA serial,
native capacity and partition boundary, and maps filesystem-relative sectors
into the bounded final range. Writes are flushed and read back. Normal file
operations do not transfer the entire vault. Double superblocks and the append
journal are retained.

- Concealment requests persistence; editing uses temporary exposure. Confirm
  power-cycle survival and capacity reporting on the actual drive and adapter.
  Do not extend NTFS into a surviving vault.
- Automatic crash/restart reconcealment and rollback are not implemented.
  An interruption can leave capacity exposed or an operation incomplete.
- Deleted/replaced file sectors are not reclaimed. There is no new compactor,
  integrated editor, encryption or timestamp display.
- Text preview remains limited to 1 MiB. Imports/exports can leave normal files
  on the host; old `.nth` files and logs remain. New text previews are excluded
  from the audit log, but paths and operation metadata are logged.
- Resizing uses [Get-PartitionSupportedSize](https://learn.microsoft.com/en-us/powershell/module/storage/get-partitionsupportedsize)
  and [Resize-Partition](https://learn.microsoft.com/en-us/powershell/module/storage/resize-partition),
  which resizes the partition and underlying filesystem. No raw NTFS relocation
  or formatting is attempted.

## Direct-only interface and CLI

The GUI contains HPA Storage and Disk Tools. HPA storage preparation lives
on HPA Storage alongside opening, editing and closing. The top status reports whether a direct HPA editing session is open. Closing and concealing also
brings the normal NTFS volume online; there is no separate Normal disk tab.
Local-image selection, creation, writing and recovery controls are removed from
the GUI. Import file opens a picker and imports immediately; per-file export remains.

Image commands remain available in the CLI for software tests and explicit
recovery work. Direct mode locks the target fields until the vault is closed.

Existing image commands remain unchanged. Direct commands use:

```text
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL create
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL list
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL verify
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL mkdir /documents
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL put SOURCE /documents/file.txt
nothingthere-store.exe --disk N --size-mib M --serial ATA_SERIAL get /documents/file.txt OUTPUT
```

Direct commands require a prepared offline disk with native capacity exposed.
They never automatically shrink or expose it. The GUI orchestrates those
steps through `disk_workflow.ps1`. The low-level `--destroy-hpa` command only
zeroes; use the GUI workflow for automatic exposure and extension.

## Verification status

Software tests cover image CRUD/hash/corruption checks, the sector storage layer
inside a file-backed region with outside canaries, damaged-superblock fallback,
and mocked Windows workflows for planning, shrink/extend, refusals and failures.
They do not exercise actual ATA commands, NTFS resizing, USB disconnects or the
complete GUI on physical hardware. See [HARDWARE_TEST.md](docs/HARDWARE_TEST.md).

Previous instructions are retained in [V0_3_REFERENCE.md](docs/V0_3_REFERENCE.md).
