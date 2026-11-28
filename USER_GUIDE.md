# NothingThere user guide for Windows

This guide uses a disposable SATA SSD or HDD and a compatible USB-to-SATA reader. The project was evaluated on Windows 11 with a BR60G SATA SSD, Adata Premier Pro SP900 SATA SSD and an SSK USB bridge.

**You can create a text file on a spare drive and get it back.** You can do the walkthrough with the Windows app and File Explorer. The PowerShell checks are optional.

The spare drive has two parts: an ordinary volume you can open in File Explorer, and space that NothingThere reserves for your encrypted files. The app calls this space the **Host Protected Area (HPA)**. When the vault is open, you work with its files inside NothingThere and the ordinary volume goes offline. After **Close & hide vault** succeeds, the ordinary volume is available in Explorer again. Keep the app and your original test file on your PC so you can still reach them while the vault is open.

| What do you want to do? | Start here |
| --- | --- |
| Set up a new drive and test one file | [Choose the hardware](#1-choose-the-drive-and-reader), then follow sections 2–8 |
| Retrieve a file already in a vault | [Start the app](#2-get-the-app-and-start-it), identify the disk in section 3, then [open the existing vault](#8-reopen-and-recover-your-test-file) |
| Make the normal drive available in Explorer again | [Close and hide the vault](#7-close-the-vault-and-use-the-normal-volume) |
| Understand what happens when a tripwire file is selected, opened or exported | [Tripwire files](#tripwire-files) |
| Share a password-protected backup | [Export choices](#9-export-choices) |
| Resolve a refusal or a capacity mismatch | [Troubleshooting](#10-troubleshooting) |

**Before changing a disk:** use a dedicated test drive, back up its ordinary files elsewhere, and keep the application, test source and planned export destination on a different disk. Create can shrink a partition. **Erase & reclaim** permanently removes vault contents. Leave **Create tripwire file** unused during this walkthrough. An armed entry, including an older timed tripwire, can cause permanent loss of the whole vault during preview or export, including a whole-vault backup.

## 1. Choose the drive and reader

1. Choose a spare **SATA** SSD or HDD that supports HPA and uses **512-byte logical sectors**. A **60 GB** drive worked in our tests. This version supports physical drives up to **128 GiB** (about **137.4 GB**), so a drive sold as **128 GB** is also within the size limit. The limit applies to the whole drive: a **64 GB partition on a 256 GB drive** still exceeds it. Use a drive separate from the one running Windows. For an M.2 drive, check that its interface is SATA; an NVMe drive uses a different interface.
2. For the normal Explorer volume demonstrated here, use an **MBR disk with one healthy, unencrypted, non-active primary NTFS data partition**. The automatic resizing workflow rejects boot/system, GPT, dynamic and multiple-partition layouts. A RAW disk is supported for vault storage, but its ordinary region stays unformatted and will not appear as a usable NTFS volume.
3. Choose a USB-to-SATA bridge that passes ATA commands. In the linked ShredOS discussion, find the table of recommended bridges, check the **HPA** column, and match the exact model and, when available, the controller and USB vendor/product IDs. Examples in that table include an SSK 2.5-inch JMS580 enclosure (`152d:0580`) and the UNITEK S1232A (`152d:b581`). Windows Device Manager can show these IDs under the USB device’s **Properties → Details → Hardware Ids**. [ShredOS USB adapter compatibility table](https://github.com/PartialVolume/shredos.x86_64/discussions/128)
4. Treat the table as a shortlist from Linux testing. An SSK bridge worked in the project trials, although Windows sometimes needed a physical reconnect to see the new capacity. A separate UNITEK **S233A** produced identification failures in recorded runs. The **S1232A** in the table is a different model. Verify your own reader, drive and Windows combination in section 3. Ordinary file copying tests neither the HPA query nor the capacity change. The ShredOS secure-erase commands are unnecessary for this guide.

## 2. Get the app and start it

1. Open the [project repository](https://github.com/Zining77721/ICT3215-Digital-Forensics). Use **Code → Download ZIP** and extract the whole project to a writable local folder on the host PC, or use your existing checkout. Keep the folder available for later sessions.
2. Check that **NothingThere.exe** sits beside **disk_workflow.ps1**, **export_zip.ps1**, the **bin** folder containing **nothingthere-ata.exe** and **nothingthere-store.exe**, and the **third_party** folder containing **7-Zip** and **SharpZipLib**. Use files from the same checkout. The supplied binaries let you skip compilation.
3. Right-click **NothingThere.exe** and select **Run as administrator**. Alternatively, open PowerShell as administrator, change to the extracted project directory, and run:

   ```powershell
   .\NothingThere.exe
   ```

4. Look for **Detect disks**, **Test ATA**, the **HPA Storage** and **Disk Tools** tabs, and the console. Progress and recovery instructions appear in the console. Detailed diagnostics go to `nothingthere-gui.log` beside the app. Disk preparation uses Windows Storage PowerShell and the BitLocker WMI provider. If your computer blocks the scripts under organizational policy, use an approved Windows lab machine.

**Ready to continue?** If you see **Detect disks** at the top of the window, go straight to section 3. Developers who want to compile their own copy can follow the [build instructions](README.md#build-and-launch).

## 3. Identify the physical disk and test ATA

1. For a first setup, click **Detect disks** before connecting the external reader. Note which disks already exist. Connect the reader with the spare drive installed and click **Detect disks** again.
2. Select the new disk in the dropdown. Compare its connection type, reported capacity and identity with your spare device. Disk numbers can change after reconnecting. A drive letter such as `F:` identifies a volume, while a number such as `PhysicalDrive2` identifies an entire disk. Never assume the example disk number is yours.
3. Click **Test ATA**. Read the console. Check that **ATA IDENTIFY** returns the expected SSD model and ATA serial and that the serial field fills automatically. Windows may show the USB enclosure’s serial elsewhere. Record the **ATA drive serial** for future comparisons.
4. Look for **current addressable sectors** (how much space the drive shows now) and **native sectors** (its full size). For a fresh, unrestricted spare, these numbers should match and **HPA state** should read **disabled**. If the output says it retried a legacy command, read the final verdict. Continue only after the test succeeds and you recognize the drive. If you see **FAIL** or **INCONCLUSIVE**, use [Troubleshooting](#10-troubleshooting) before creating anything.
5. **Choose the correct workflow.** If you already have a NothingThere vault, use **Open vault** in section 8. If you expected an unused drive but see an active restriction, stop and identify what is on it. If the drive is the intended unrestricted spare, proceed to the plan.

**What passed?** This probe checks the commands reported in its output, including drive identification and capacity queries. Creating a reservation, verifying a changed boundary and recovering a known file provide separate evidence that the complete workflow works.

## 4. Plan how much space to reserve

1. Start with the ordinary test disk online, at native capacity. Close files or Explorer windows using that volume.
2. Enter a whole number in **HPA size** in MiB. For example, `64` requests a 64 MiB reservation. Pick an amount that fits your file data plus metadata and working space. You may choose another size within the supported range.
3. Select **Disk Tools → Plan / shrink check**. This checks the layout, supported NTFS shrink limit and proposed boundary without resizing the disk.
4. Read the result. Proceed on a successful plan for the intended disk. Windows needs enough shrinkable space to leave the normal partition before the vault with a safety gap of at least 1 MiB. Total free space in Explorer can exceed the amount Windows can shrink.

The size is the total reserved tail region. Increasing the field on an existing vault does not add a second reservation. Use **Open vault** to access existing contents. Changing the reservation through recreation requires verified external copies of anything you intend to keep.

## 5. Create the encrypted vault

1. On the PC, open **File Explorer**, type `%USERPROFILE%` in the address bar and press **Enter**. Create a folder called **NothingThere-Test** there. Open **Notepad**, type `This is my NothingThere test file.`, then choose **File → Save as**. Save it in that folder as **known.txt**, using **UTF-8** encoding. Close Notepad. Keep this original for the comparison in section 8.
2. In **HPA Storage**, click **Create vault**. Check the target again before accepting the prompt about shrinking the normal volume and taking the disk offline.
3. Enter and confirm a password of **12–128 printable ASCII characters**. Keep it somewhere you can retrieve it. There is no password reset. Blank passwords are supported only when accessing an existing unencrypted legacy vault.
4. Under **Optional password lockout**, leave **Failed attempts** blank for unlimited retries. To enable a lockout, enter **1–999** failed attempts, a counting window of **1–10,080 minutes**, and a lockout duration in that same minute range. For example, **3 / 10 / 5** locks access through this installation for five minutes after three failures within ten minutes. A successful unlock clears the count. The local policy cannot limit guesses against an independently acquired vault.
5. Wait for the creation workflow to complete. It prepares the partition if necessary, takes the ordinary disk offline and initializes encrypted storage in the final sectors. A new empty vault opens in **HPA Storage**. The normal NTFS volume being unavailable during editing is expected.

The physical workflow stores the filesystem directly in the reservation. You do not need to create a local `.nth` file, choose a vault-image path, or copy a container onto the normal volume.

## 6. Import, inspect and verify a file

1. With the vault open, click empty space in the file list to select the root. Click **Create folder**. Select the newly created folder, click **Rename**, type `Documents` and press **Enter**.
2. Select **Documents**, click **Import file**, and choose your original **known.txt** on the other disk. Import copies its contents into the vault. The original remains where you saved it. If a destination name already exists, inspect the replacement prompt.
3. Click the folder arrow to expand it. Locate **known.txt**, check its **Type** and **Bytes**, select it and click **View / edit text**. Confirm the sentence matches. For the hash demonstration, close the editor without changing the file. If you deliberately edit a file, use **Save to vault** to commit the change.
4. Click **Verify files**. The encrypted store checks metadata authentication, allocation bounds, file authentication tags and CRCs. A successful result verifies the stored files. Section 8 checks a recovered file against your independent original.

| Other file actions | How they work |
| --- | --- |
| Select an import destination | A selected folder receives the import. A selected file uses its parent. Empty list space selects the root. |
| Import several files | Drag files from Explorer onto a folder or empty list space. The app validates the batch. Use the file picker for a single file if drag-and-drop is unavailable. |
| Rename or move | Double-click a name or click **Rename**. Enter saves and Escape cancels. Drag an existing vault item to a folder, or to empty space for the root. |
| Delete | Select a file or an empty folder and click **Delete**. Successful changes take effect in the vault immediately. Deletion releases storage for reuse. |
| Work with other formats | The built-in editor supports UTF-8 text up to 1 MiB. Some other encodings open read-only. For larger files or binary files you created, use **Export copy** and the appropriate external application. |

### Tripwire files

In **HPA Storage**, the **Create tripwire file** button beside **Import file** is available for an open, encrypted physical vault. The creation dialog defaults to **No**. Accepting it adds an armed text entry to the current destination folder. The app generates the file itself and initially names it `Tripwire.txt`, using a numbered name if needed. Creating it leaves the other files in place. The destructive action happens later, when NothingThere tries to read the armed entry for viewing or export.

| Action in NothingThere | What happens |
| --- | --- |
| Open the vault, list its files, single-click the entry, or choose **Verify files** | The vault remains intact. You can inspect the list without opening the file contents. |
| Rename or move the armed entry | It stays armed under its new name or location. A filename alone cannot establish whether a file is safe to preview. |
| Choose **View / edit text** or **Export copy** on the armed entry | NothingThere withholds the file contents and starts erasing **every file and folder in this vault**. There is no second confirmation. |
| Choose **Export copy** on an ordinary file | The selected ordinary file is exported individually. |
| Choose **Export private 7z** for a vault containing an armed entry | The export reads the whole vault. When it encounters the armed entry, it triggers the same erasure even if another file was selected. The backup does not complete. |

After successful erasure, the app verifies the overwrite and conceals the reserved space again. The ordinary Windows partition stays at its prepared size. Previously exported copies on other disks remain available. An older tripwire created with a lockout timer also triggers erasure in this version. These behaviors apply to reads through NothingThere; an independent tool reading raw disk sectors does not activate the tripwire.

## 7. Close the vault and use the normal volume

1. Save or discard editor changes and close the editor. Click **HPA Storage → Close & hide vault**. Closing the main window alone is not the completion step.
2. Wait for verification. The app checks stored files, reapplies the reduced drive capacity and compares the ATA reading with the Windows and available bridge readings before returning the normal NTFS volume online.
3. If explicitly prompted to reconnect drive power, follow the console instructions for the selected external device. Leave the app open while it waits. A reconnect can assign a different disk number. Confirm the same SSD identity if asked to select it again.
4. After successful completion, open **File Explorer → This PC** and open the normal NTFS volume with its assigned drive letter. Your ordinary files should be available. The vault files live beyond the reported disk boundary. Explorer's **Used space** includes NTFS metadata even on an otherwise empty volume. Its volume capacity can differ from physical disk capacity because of partition offsets and gaps.

**Optional capacity check.** After Close has completed, use **Test ATA** on the same drive. Subtract visible sectors from native sectors and multiply by 512 bytes. For the project's 120 MiB example, `(117231408 - 116985648) × 512 = 125829120 bytes`, exactly 120 MiB. Your values depend on your disk and requested size. This checks concealment. The export comparison below checks file recovery.

## 8. Reopen and recover your test file

1. Start the same installation as administrator. If the reader was reconnected, use **Detect disks** and **Test ATA** to identify it again.
2. Click **HPA Storage → Open vault** and supply the original password. Use a blank field only for a known unencrypted legacy vault. The app identifies the existing reserved size, takes the normal volume offline, exposes the required sectors and verifies the vault before showing its contents.
3. Expand **Documents**, select the **known.txt** you imported, and choose **Export copy**. Save it as **known-recovered.txt** in the **NothingThere-Test** folder on your PC. Open the recovered file in Notepad. If you followed this walkthrough without editing the file, it should say `This is my NothingThere test file.` You now have both the original and the recovered copy.
4. **Optional exact comparison.** To check every byte, open **Start**, type **PowerShell** and open it. With both files in the folder from section 5, paste the following lines and press **Enter**:

   ```powershell
   $original = Get-FileHash -Algorithm SHA256 -LiteralPath "$env:USERPROFILE\NothingThere-Test\known.txt" -ErrorAction Stop
   $recovered = Get-FileHash -Algorithm SHA256 -LiteralPath "$env:USERPROFILE\NothingThere-Test\known-recovered.txt" -ErrorAction Stop
   $original.Hash
   $recovered.Hash
   $original.Hash -eq $recovered.Hash
   ```

   Substitute your actual paths. Two matching hashes and **True** show that the recovered bytes match the original. If you edited the vault file in section 6, compare against the expected edited version instead.
5. Finish with **Close & hide vault** and wait for the normal volume to return. A first-run demonstration is complete when the stored file verifies, Close reports matching capacity, and the independently exported file matches its source after reopening.

## 9. Export choices

| Goal | Action and result |
| --- | --- |
| Read one ordinary file outside NothingThere | **Export copy** creates a plaintext file on the destination volume. Anyone with access to that copy can read it. |
| Back up the entire encrypted vault | For a vault known to contain **no armed files**, choose **Export private 7z** while it is open and save to a different disk. The archive contains an encrypted inner ZIP inside a 7z container with encrypted headers. Wait for the successful export message. |
| Verify the private archive independently | Open it with 7-Zip and enter the vault password to list the protected archive. Open or extract the inner archive and supply the same password again if requested. Compare a recovered sample with its original. Windows Explorer can show a generic extraction error for encrypted archives. |

**Armed or unfamiliar vaults:** a whole-vault export reads the entries and can trigger permanent erasure without another confirmation. Listing and **Verify files** leave armed entries intact. In this version the GUI requires an encrypted-vault password for **Export private 7z**.

Vault encryption protects each file payload with AES-256-GCM. Someone who independently acquires the exposed reservation can still see descriptive metadata such as paths and sizes. While text is open in the editor, plaintext is present in memory. Closing the editor clears selected application buffers. Source files, individual exports, clipboard copies and earlier memory captures have their own lifetimes.

## 10. Troubleshooting

| What you see | What to do |
| --- | --- |
| PowerShell says a script “cannot be loaded” or “is not digitally signed” | Read the path in the error. During a software test it may point to a copy under the Windows temporary folder. Check that you extracted the full project locally and that your Windows policy permits its scripts to run from that location. On a managed PC, ask the administrator for an approved location. This error occurs before the named script runs, so it gives no result about your SSD reader. |
| The SSD is visible in Explorer but ATA identification fails | Error 55 means Windows reported the device unavailable. **Test ATA** briefly waits and reopens the drive automatically. If the probe still fails, check its connection and power, then use **Detect disks** and select the intended drive again. Error 1117 indicates an I/O failure. Try a previously verified drive–reader pair before any capacity change. |
| The plan reports overlap, insufficient space or an unsupported layout | For insufficient shrinkable space, choose a smaller whole-MiB size and rerun the plan. For an active, encrypted or unsupported partition layout, use **Disk Tools → NTFS help** and a suitable dedicated data disk. Formatting or deleting partitions is unnecessary for diagnosing the failure. |
| The disk already has a capacity restriction | If it is your existing vault, choose **Open vault**. If the restriction is unexpected, retain the current state and inspect the identities and receipts before making changes. |
| The drive vanishes from Explorer | During an open vault session this is expected. For ordinary NTFS access, complete **Close & hide vault**. A RAW normal region has no filesystem to mount. |
| The drive, reader and Windows disagree on capacity | Leave the disk offline and follow the reconnect prompt. If the wait expires, detect the returned drive, check its identity and retry the indicated workflow. **Bring online** alone does not complete the capacity verification. |
| Wrong password, cooldown or missing vault header | Verify disk identity and use the password for that vault. Observe the displayed unlock time during a cooldown. If Open could not restore the boundary, follow the **retry Close & hide vault** instruction. Avoid creating a new vault over the target. |
| Session interrupted during an edit | Re-identify the disk, reopen the existing vault and inspect the file before repeating a write. A completed change can survive an interrupted session. A process crash may also leave the full capacity exposed until a successful Close. |
| Creation failed after resizing | Read the last completed stage. A successful shrink can remain in effect after a later failure. Preserve logs and receipts and inspect the actual partition and capacity before retrying. |
| The archive extractor reports an unspecified error | Use 7-Zip with the vault password. Confirm the export finished successfully and that you selected the private archive. |

**Where to find evidence.** Keep `hpa-state-*.json` receipts, `operation-N.json` stage records and `nothingthere-gui.log` with the installation on the host disk. Keep the matching runtime files when returning to an interrupted session. Record the app version, reader revision, SSD model, native/visible sector counts, requested size and final verdict when reporting a problem. Review logs for personal paths and device identifiers before sharing them.

## 11. Retire a vault and reclaim its capacity

Use **Close & hide vault** whenever you intend to keep the vault. **Disk Tools → Erase & reclaim** is for permanently retiring it. Before choosing it, verify any external copies you intend to keep.

1. Select and identify the correct disposable drive. Choose **Erase & reclaim** and inspect the confirmation. It shows the detected reservation size, disk and ATA serial. The application detects the size independently of the size entry field.
2. Cancel if any value is unexpected. Confirm only when you intend to erase that vault. This operation uses explicit confirmation and does not require the vault password.
3. Wait for the overwrite, zero readback and native-capacity checks. Follow a reconnect prompt if Windows retains the previous capacity. After verification, the workflow can extend a supported NTFS partition. A RAW normal region stays unformatted.
4. Confirm that Windows reports the restored capacity and that your ordinary test file is accessible. Zero readback verifies the addressed reservation. Copies on other volumes remain. If reclaim pauses, retain the receipts and follow the indicated retry path on the same drive.

For implementation details and extended checks, see the [project README](README.md), [architecture](docs/ARCHITECTURE.md), [encryption verification](docs/ENCRYPTION_VERIFICATION.md) and [editor memory cleanup](docs/PLAINTEXT_MEMORY_CLEANUP.md).
