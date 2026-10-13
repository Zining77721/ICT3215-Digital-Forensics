# NothingThere v0.3 — guided Windows HPA vault prototype

NothingThere v0.2 combines the verified Windows ATA pass-through path with a
temporary HPA lifecycle, a sector-based custom filesystem, raw HPA image
transfer, integrity verification, and verified destruction.

## Run the Windows GUI

Launch:

```powershell
Set-Location 'E:\Y3T1\DF\DF Project\ata-reader-test'
.\NothingThereApp-v0.3.exe
```

Windows requests Administrator permission because physical-disk commands need
elevation. The redesigned GUI separates the two everyday modes from the
low-level research controls:

- **Open hidden vault** automatically takes the disk offline, exposes native
  capacity, recovers the HPA into a new working `.nth` file, verifies it, and
  lists the concealed files.
- **Save changes & return to normal disk** writes and verifies that working
  vault, re-enables the HPA, brings the NTFS partition online, and opens it in
  File Explorer.
- **Open normal disk in Explorer** is a convenience action for an already
  concealed and prepared disk. It deliberately does not create the HPA.
- **Vault files** provides create, list, CRC verification, folder creation,
  import, export, rename, and delete operations.
- **Advanced setup and evidence tools** retains every individual ATA/HPA action
  for first-time setup, demonstrations, and audit evidence.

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

## Build and software-only test

Open PowerShell and run:

```powershell
Set-Location 'E:\Y3T1\DF\DF Project\ata-reader-test'
.\build.ps1
.\tests\test_store.ps1
```

A successful test ends with:

```text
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
