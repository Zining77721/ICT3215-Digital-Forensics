# NothingThere v0.2 hardware verification protocol

Use only the disposable drive. Disconnect unrelated removable drives where
practical. Save the complete console transcript and screenshots as project
evidence.

## 1. Record the identity baseline

Run from Administrator PowerShell:

```powershell
Set-Location 'E:\Y3T1\DF\DF Project\ICT3215-Digital-Forensics\ata-reader-test'
.\nothingthere.exe --list
Get-Disk | Format-Table Number,FriendlyName,SerialNumber,BusType,Size,IsOffline
.\nothingthere.exe --disk 2
```

Record all three identities separately:

- Windows disk number;
- USB bridge name/serial from `--list` and `Get-Disk`; and
- SATA drive model/serial returned by ATA IDENTIFY.

Expected SSK evidence is a successful ATA IDENTIFY, a credible legacy READ
NATIVE MAX result, and HPA/DCO query results. Stop if the selected identity is
not the disposable device.

## 2. Verify the custom filesystem without hardware

```powershell
.\build.ps1
.\tests\test_store.ps1
```

This checks creation, directory creation, import, list, export, rename, delete,
re-open persistence, live-file CRC-32, SHA-256 import/export equality, and
detection of an intentionally modified data sector.

## 3. Prove the proposed HPA boundary is safe

```powershell
.\nothingthere.exe --plan-hpa --disk 2 --size-mib 64
```

Require `PLAN VERDICT: READY`. Record the native sector count, planned visible
sector count and hidden LBA range. Do not continue on GPT, an unreadable layout,
an existing HPA, a partition overlap, or any inconsistent capacity result.

## 4. Test the hidden-range data path before changing capacity

Take the disk offline, create a known store, and save hashes:

```powershell
Set-Disk -Number 2 -IsOffline $true
.\nothingthere-store.exe create .\vault.nth 64
.\nothingthere-store.exe mkdir .\vault.nth /documents
.\nothingthere-store.exe put .\vault.nth C:\Evidence\known.txt /documents/known.txt
.\nothingthere-store.exe verify .\vault.nth
$originalImageHash = (Get-FileHash -Algorithm SHA256 .\vault.nth).Hash
```

Write and verify it against the disk:

```powershell
.\nothingthere.exe --write-hpa-image --disk 2 --image .\vault.nth --serial SZHYP015100802G0134
```

The command must report that write, flush and byte-for-byte read-back passed.
Before an HPA exists, independently export the same range to a new filename and
compare the whole-image SHA-256 values:

```powershell
.\nothingthere.exe --read-hpa-image --disk 2 --image .\baseline-readback.nth --size-mib 64 --serial SZHYP015100802G0134
$readbackHash = (Get-FileHash -Algorithm SHA256 .\baseline-readback.nth).Hash
$originalImageHash
$readbackHash
```

The two hashes must be identical, and `nothingthere-store verify` must pass on
the read-back image.

## 5. Test concealment

```powershell
.\nothingthere.exe --create-hpa --disk 2 --size-mib 64 --serial SZHYP015100802G0134
.\nothingthere.exe --disk 2
```

Require:

- the SET MAX command is accepted;
- post-command ATA IDENTIFY reports the planned visible count;
- current sectors are smaller than native sectors; and
- the difference is exactly 131072 sectors for a 64 MiB image on a 512-byte
  sector drive.

Windows may cache the old `Get-Disk` size until the USB device is rescanned.
ATA IDENTIFY is the command-level verification. A power cycle normally removes
this temporary HPA, so re-run `--disk 2` after any unplug/restart.

## 6. Test exposure and file recovery

```powershell
.\nothingthere.exe --restore-native --disk 2 --serial SZHYP015100802G0134
.\nothingthere.exe --read-hpa-image --disk 2 --image .\after-hpa.nth --size-mib 64 --serial SZHYP015100802G0134
.\nothingthere-store.exe verify .\after-hpa.nth
.\nothingthere-store.exe get .\after-hpa.nth /documents/known.txt .\known-recovered.txt
Get-FileHash -Algorithm SHA256 C:\Evidence\known.txt
Get-FileHash -Algorithm SHA256 .\known-recovered.txt
```

Require restoration to the native sector count, a valid store CRC result and
matching source/recovered SHA-256 hashes.

## 7. Test modification and reconcealment

Modify the exported store, verify it, write it back and reconceal:

```powershell
.\nothingthere-store.exe put .\after-hpa.nth C:\Evidence\second.txt /documents/second.txt
.\nothingthere-store.exe verify .\after-hpa.nth
.\nothingthere.exe --write-hpa-image --disk 2 --image .\after-hpa.nth --serial SZHYP015100802G0134
.\nothingthere.exe --create-hpa --disk 2 --size-mib 64 --serial SZHYP015100802G0134
```

Repeat Step 6 and confirm both files. This establishes persistence across two
conceal/expose cycles.

## 8. Test verified destruction

```powershell
.\nothingthere.exe --restore-native --disk 2 --serial SZHYP015100802G0134
.\nothingthere.exe --destroy-hpa --disk 2 --size-mib 64 --serial SZHYP015100802G0134
```

Require the byte-for-byte zero read-back verdict. Exporting the region after
this operation should no longer open as a NothingThere filesystem. Native
capacity remains exposed.

## What the evidence proves

Together, these results demonstrate:

- actual named ATA commands passed through SAT and the SSK USB bridge;
- the reported capacity changed and was independently read back through ATA
  IDENTIFY;
- a structured filesystem image occupied the exact sectors later concealed by
  the HPA;
- imported bytes survived conceal/expose cycles unchanged; and
- the entire selected hidden range was overwritten and verified during
  destruction.

They do not prove permanent HPA behaviour, support for a different reader or
drive, GPT safety, resistance to specialised forensic detection, or secure
removal of working copies created on the Windows filesystem.
