> Historical v0.3 reference. For the current v0.4 workflow, see ../README.md.

# NothingThere v0.3 — guided Windows HPA vault prototype

NothingThere v0.3 combines the verified Windows ATA pass-through path with a
temporary HPA lifecycle, a sector-based custom filesystem, raw HPA image
transfer, integrity verification, and verified destruction.

## Run the Windows GUI

Launch:

```powershell
Set-Location 'E:\Y3T1\DF\DF Project\ICT3215-Digital-Forensics\ata-reader-test'
.\NothingThereApp-v0.3.exe
```

Windows requests Administrator permission because physical-disk commands need
elevation. The GUI is arranged around four tasks, not a long technical
checklist:

- **Setup & hide** identifies the disposable drive, creates the local working
  vault, checks the boundary, writes and verifies the image, and activates the
  HPA through one guided action.
- **Hidden files** opens the hidden vault for editing, lists its contents, shows
  CRC-verified `.txt` content in the application, imports/exports files, and
  saves the changes back into the HPA.
- **Normal disk** verifies that ATA reports an enabled HPA before bringing the
  reduced-capacity NTFS disk online and opening it in File Explorer.
- **Evidence & recovery** retains individual low-level commands for controlled
  demonstrations, recovery and destruction.

The **FILE LOCATION** banner always states whether the files are in a visible
local `.nth` working copy or in the physical drive's final HPA sectors. The
**Live console** remains visible on every tab and shows the current instruction,
command result, verification verdict, exit code and text-file preview.

The everyday lifecycle is:

1. Create a working vault, then add files on **Hidden files**.
2. Return to **Setup & hide** and choose **Check, write & hide vault**.
3. Use **Verify HPA & open File Explorer**. Explorer sees only the reduced
   normal NTFS capacity and cannot browse the custom filesystem in the HPA.
4. To inspect concealed data, choose **Open hidden vault**, select a file, and
   choose **View selected .txt**. To create an ordinary Windows copy, use
   **Export copy**.
5. Choose **Save changes & hide again** before returning to normal-disk mode.

Start with **Detect disks**, enter the confirmed physical-disk number, and run
**Test ATA**. A successful test automatically copies the drive-reported ATA
serial into the safety field. Run **Plan HPA** before enabling any first-time
changing operation. Selecting a row in the vault file list copies its path into
the Vault path field. Hover over a button for an explanation or use the Help
button for the complete mode transition.

The intended finished layout is an MBR/NTFS partition ending at least 1 MiB
before the HPA boundary. In normal mode, File Explorer reports the reduced
capacity: for example, a nominal 60 GB disk with a 1 GB HPA exposes roughly
59 GB to Windows. A freshly formatted volume will not show exactly zero bytes
used because NTFS metadata consumes some visible space. The concealed custom
filesystem is not mountable by Explorer; it is displayed inside NothingThere.

This is destructive research software for a disposable SATA test drive. It is
not ready for important data. The HPA implementation is deliberately limited
to the tested legacy 28-bit command family and uses a temporary setting that is
normally cleared by a drive power cycle.

## Components

- `NothingThereApp-v0.3.exe`: native Windows graphical interface. It runs operations
  in a background worker so the window remains responsive and retains the
  backend safety checks and exact confirmations.
- `assets/nothingthere-icon.png` and `assets/nothingthere.ico`: generated source
  artwork and the multi-resolution Windows application icon embedded at build
  time through `nothingthere.rc`.
- `nothingthere.exe`: disk inventory, ATA/HPA diagnostics, read-only planning,
  temporary HPA creation/restoration, raw HPA-image transfer and zeroing.
- `nothingthere-store.exe`: the custom filesystem stored inside an image of the
  HPA region. It supports directories, import/export, replacement, rename,
  deletion, listing, timestamps, bounds checking, duplicate superblocks and
  CRC-32 verification.
- `tests/test_store.ps1`: repeatable positive, persistence, SHA-256 round-trip,
  CRUD and deliberate-corruption tests.

The custom filesystem is append-only in this version. Deletion removes a file
from the live namespace but does not reclaim its earlier sectors yet.

## What an `.nth` file is

`.nth` is the project-specific **NothingThere vault image** format. It is not a
Windows filesystem and Windows does not mount it. `nothingthere-store.exe
create IMAGE SIZE_MIB` creates a fixed-size, 512-byte-sector-aligned image and
writes two versioned superblocks. File and directory changes are appended as
journal records containing normalized paths, timestamps, sizes and CRC-32
integrity values. Imported file bytes follow their records in the image.

The extension is only a name identifying this format; the validation comes
from the internal `NTHFS1` magic/version, duplicate superblocks, bounds checks
and CRC-32 values. The complete image is written byte-for-byte into the final
disk sectors and then hidden by ATA SET MAX.

### NTHFS1 layout and file storage

NTHFS1 is a project-specific, minimal append-only filesystem image. It uses
established filesystem patterns, but its exact on-disk layout is defined by
this project and is not compatible with NTFS, FAT, ext4 or an archive format.

```text
512-byte sector 0     primary NTHFS1 superblock
512-byte sector 1     backup NTHFS1 superblock
sector 2 onward       append-only NTHREC1 journal records
                      followed by each record's sector-aligned data
remaining sectors     unused capacity reserved for later records
```

Each superblock records the format version, sector size, total sectors, next
free sector, next sequence number and a CRC-32. Updates write and flush the
backup copy before the primary copy. On opening an image, the implementation
chooses the newest valid copy and rejects incorrect magic, version, CRC or
bounds.

Each journal record contains an operation type (`Put`, `Mkdir`, `Delete` or
`Rename`), a monotonically increasing sequence number, timestamp, path, data
length, data CRC-32 and header CRC-32. A `Put` record is followed by the file's
original bytes, padded to a 512-byte boundary. Opening the vault scans the
journal from sector 2 and reconstructs the latest live directory and file
namespace in memory. Replacement and deletion append new records; this version
does not yet reclaim the sectors occupied by older records.

NTHFS1 is not encrypted. Paths and file contents may be readable with a hex
editor or recovered by forensic carving. CRC-32 detects corruption; it does
not provide confidentiality or authentication. File Explorer cannot mount the
format because there is no Windows filesystem driver. At this stage it can be
read by the NothingThere GUI, `nothingthere-store.exe`, a hex editor, or an
independently written parser based on `nothingthere_store.cpp`.

## How the current implementation works end to end

| Stage | Implementation | Verification |
|---|---|---|
| Identify | `nothingthere.exe` opens the selected `PhysicalDrive` and sends ATA commands through the Windows SCSI/SAT pass-through path. | ATA model, serial, current capacity, native capacity, HPA and DCO results are printed. |
| Build vault | `nothingthere-store.exe` creates and edits a fixed-size local `.nth` image. | Both superblocks, record bounds, header CRCs and live-file CRCs are checked. |
| Plan | The backend calculates the proposed visible boundary and inspects the partition table. | It refuses an existing capacity restriction, GPT, system disks, overlap or an insufficient safety gap. |
| Write | The complete `.nth` image is written to the final native sectors while the disk is offline. | The range is flushed, read back and compared byte-for-byte. |
| Conceal | ATA `SET MAX ADDRESS` changes the maximum address reported by the drive. | ATA IDENTIFY must report fewer current sectors than native sectors and `HPA state: enabled`. |
| Normal use | Windows brings only the reduced-capacity NTFS area online. | File Explorer sees the normal partition but cannot address or list the final HPA sectors. |
| Open vault | The app takes the disk offline, restores native capacity and copies the final range into a new local `.nth`. | The recovered image is verified and its NTHFS1 journal is scanned before files are listed. |
| Reconceal | The edited image is written and verified again, then the same HPA boundary is enabled. | ATA capacity is checked before the visible NTFS area is brought online. |

The local `.nth` is a working copy and remains a normal Windows file until the
user removes it. Hiding the on-disk copy in an HPA does not automatically erase
that local working copy. HPA concealment is also not encryption: a capable
forensic examiner can restore native capacity and examine the final sectors.

## Existing HPAs and multiple vaults

An ATA HPA is **one maximum-address boundary**, not a list of independent
hidden partitions. With 512-byte sectors, a 64 MiB HPA contains 131,072 final
sectors. Repeating a 64 MiB operation selects the same boundary; it does not
append another 64 MiB.

The current behavior is deliberately:

1. If a 64 MiB HPA is already enabled, the planner refuses to create another
   HPA on top of it.
2. **Inspect & expose existing HPA** verifies the existing restriction, keeps
   the disk offline and restores native addressability without erasing data.
3. Reading that final 64 MiB recovers the existing `.nth` image.
4. Writing a different 64 MiB `.nth` to the same final range overwrites the
   previous image; after reconcealment there is still one 64 MiB HPA.

Therefore, the current implementation cannot store two independent 64 MiB
`.nth` images by "stacking" two HPA commands. To preserve the first vault and
increase the hidden capacity to 128 MiB, the safe current migration is:

1. recover and verify the existing 64 MiB vault;
2. create one new 128 MiB `.nth` image;
3. export/import the live files from the old image into the new image;
4. verify the new image;
5. confirm that the visible partition leaves room for a 128 MiB boundary;
6. write and verify the complete 128 MiB image; and
7. create one 128 MiB HPA.

For this prototype, **one larger NTHFS1 image is preferable to multiple images**.
It already supports many files and directories, so `/vault-one` and
`/vault-two` can provide logical organization without inventing multiple ATA
boundaries. These directories are organizational only; they are not separate
security or encryption domains.

A future version could add either a tested grow/migration command or a separate
container table that divides one HPA into multiple indexed NTHFS1 slots. The
container approach would require new metadata redundancy, slot-boundary checks,
recovery rules and GUI selection, while providing little benefit unless the
project specifically requires independently replaceable vault images. It is
not implemented in v0.3.

## Build and software-only test

Open PowerShell and run:

```powershell
Set-Location 'E:\Y3T1\DF\DF Project\ICT3215-Digital-Forensics\ata-reader-test'
.\build.ps1
.\tests\test_store.ps1
```

A successful test ends with:

```text
TEXT PREVIEW TEST PASSED - CRC-verified content was displayed
CORRUPTION TEST PASSED - modified file data was rejected
ALL STORE TESTS PASSED
```

## Custom filesystem commands

```powershell
.\nothingthere-store.exe create .\vault.nth 64
.\nothingthere-store.exe mkdir .\vault.nth /documents
.\nothingthere-store.exe put .\vault.nth C:\Evidence\known.txt /documents/known.txt
.\nothingthere-store.exe list .\vault.nth
.\nothingthere-store.exe verify .\vault.nth
.\nothingthere-store.exe show .\vault.nth /documents/known.txt
.\nothingthere-store.exe get .\vault.nth /documents/known.txt .\recovered.txt
.\nothingthere-store.exe rename .\vault.nth /documents/known.txt /documents/renamed.txt
.\nothingthere-store.exe delete .\vault.nth /documents/renamed.txt
```

Verify exported content independently:

```powershell
Get-FileHash -Algorithm SHA256 C:\Evidence\known.txt
Get-FileHash -Algorithm SHA256 .\recovered.txt
```

## Hardware workflow summary

Run PowerShell **as Administrator**. The example assumes the disposable SSK
path is `PhysicalDrive2`, ATA serial `SZHYP015100802G0134`, and the desired HPA
is exactly 64 MiB. Re-identify the disk every time; do not copy these identifiers
if your output differs.

```powershell
.\nothingthere.exe --list
.\nothingthere.exe --disk 2
.\nothingthere.exe --plan-hpa --disk 2 --size-mib 64
Set-Disk -Number 2 -IsOffline $true
```

Prepare and verify the filesystem image before touching the disk:

```powershell
.\nothingthere-store.exe create .\vault.nth 64
.\nothingthere-store.exe mkdir .\vault.nth /documents
.\nothingthere-store.exe put .\vault.nth C:\Evidence\known.txt /documents/known.txt
.\nothingthere-store.exe verify .\vault.nth
```

Write it into the final 64 MiB, verify a byte-for-byte disk read-back, and then
conceal that exact range:

```powershell
.\nothingthere.exe --write-hpa-image --disk 2 --image .\vault.nth --serial SZHYP015100802G0134
.\nothingthere.exe --create-hpa --disk 2 --size-mib 64 --serial SZHYP015100802G0134
.\nothingthere.exe --disk 2
```

The two changing commands require exact interactive phrases displayed by the
program. After creation, the status output must report fewer current sectors
than native sectors and `HPA state: enabled`.

To expose and retrieve the store:

```powershell
.\nothingthere.exe --restore-native --disk 2 --serial SZHYP015100802G0134
.\nothingthere.exe --read-hpa-image --disk 2 --image .\recovered-vault.nth --size-mib 64 --serial SZHYP015100802G0134
.\nothingthere-store.exe verify .\recovered-vault.nth
.\nothingthere-store.exe list .\recovered-vault.nth
.\nothingthere-store.exe get .\recovered-vault.nth /documents/known.txt .\recovered.txt
```

After modifying `recovered-vault.nth`, write that image back and reconceal it
using the same `--write-hpa-image` and `--create-hpa` commands.

To destroy the concealed range, expose native capacity first and then zero the
same size. The tool generates zeros, flushes them and verifies the complete
range byte-for-byte:

```powershell
.\nothingthere.exe --restore-native --disk 2 --serial SZHYP015100802G0134
.\nothingthere.exe --destroy-hpa --disk 2 --size-mib 64 --serial SZHYP015100802G0134
```

## Important current limitations

- HPA creation uses temporary legacy `SET MAX ADDRESS` (`0xF9`) only and refuses
  disks above the 28-bit sector limit. This matches the tested 60 GB drive but
  is not general modern-drive support.
- A USB/drive power cycle normally restores native capacity, so run the status
  check and reconceal when required.
- GPT is rejected because changing the visible end without relocating its
  backup header would damage the layout.
- Automatic resizing of an existing NTFS partition is not implemented. Prepare
  an MBR layout whose last partition ends at least 1 MiB before the planned HPA
  boundary. The GUI can bring an already-prepared volume online and open it,
  but it deliberately will not silently repartition or format a disk.
- HPA images are explicitly exported to a working file for filesystem changes;
  securely remove working copies if this matters to the experiment.
- A successful command proves the tested command/path/result, not universal
  support for every ATA bridge or drive.

Follow the complete evidence checklist in
[HARDWARE_TEST.md](docs/HARDWARE_TEST.md).
