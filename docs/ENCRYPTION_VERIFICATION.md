# NothingThere v0.9.2 encryption verification

This procedure demonstrates four separate claims:

1. a correct password recovers the original bytes;
2. a wrong password cannot open the vault;
3. a search of the acquired vault region finds no copy of a unique marker known to exist in the original file;
4. changed ciphertext is detected rather than silently decrypted.

It does not claim that the HPA or NothingThere format is invisible. NTHFS3 file
paths, logical sizes, timestamps and allocation metadata are currently visible.

This procedure applies to password-protected NTHFS3 vaults. New HPA vaults
require a password; blank-password creation is rejected before any disk changes.
Existing unencrypted NTHFS1 v1/v2 vaults can still be opened with a blank password.
Confidentiality claims do not apply to those older vaults. The software tests
check encrypted creation, blank-password rejection, existing legacy access,
and rejection of blank access to an encrypted vault.

## Before the hardware test

- Use only the disposable SATA disk and the ATA-pass-through reader already
  validated for this project.
- Keep source files and exports on another disk. Use a fresh vault with ordinary files only. Preview or export of an armed entry can erase the entire vault. Leave the failed-attempt threshold blank for the wrong-password test, or account for the configured cooldown.
- If the HPA contains an older NTHFS1 vault, export anything needed and use
  **Erase & reclaim** first. Old vaults are not encrypted automatically.
- Record the selected PhysicalDrive number, ATA model and ATA serial shown by
  **Test ATA**. Stop if any identity differs from the disposable test disk.
- Choose a unique password of 12–128 printable ASCII characters. A longer multi-word
  passphrase is preferable. Losing it makes the data unrecoverable.

## Create and verify through the GUI

1. Run `NothingThereApp-v0.9.2.exe` as Administrator.
2. Select **Detect disks**, choose the disposable disk and select **Test ATA**.
   Save the PASS output with the ATA model and serial.
3. Choose the HPA size and run **Plan / shrink check**. Continue only after
   `PLAN VERDICT: READY`.
4. Select **Create vault**. Enter and confirm the new password. Wait for successful creation. Use the detailed backend log beside the application when recording encryption diagnostics.
5. Create a small test file on another disk containing a unique marker, for
   example `NTH-SECRET-7F4C19-DO-NOT-APPEAR-IN-RAW-HPA`. Import it. A PDF, PNG or
   ZIP is also useful because its normal header is easy to search.
6. Select **Verify files**. The GUI summarizes success as **Vault verified.** In `nothingthere-gui.log`, check the detailed verification line for `metadata HMAC`, `AES-256-GCM tags`, and `CRC-32`.
7. Export a copy while the vault is open and compare SHA-256 hashes:

   ```powershell
   Get-FileHash 'C:\test\original.bin' -Algorithm SHA256
   Get-FileHash 'C:\test\exported.bin' -Algorithm SHA256
   ```

   The hashes must be identical.
8. Select **Close & hide vault** and wait until the app reports that ATA and
   Windows capacity were verified and the normal NTFS volume is online.
9. Select **Open vault**. Enter a deliberately wrong password. Opening must
   fail with the generic unlock/damage message and must not show or export files.
10. Select **Open vault** again and enter the correct password. Verify the ordinary test file, preview a supported text file and compare the exported file hash. Close and conceal again after the test.

## Raw-byte content test

Record the first reserved sector, native sector count and sector size. Confirm the acquisition actually covers the reservation. A physical-disk image ending at the concealed boundary cannot test the encrypted payload. For a whole-drive raw image with 512-byte sectors, the first reserved byte is the first reserved sector multiplied by 512. In an image containing only the reserved range, that byte is at offset zero.

Use a hex viewer in read-only mode on the acquired copy. First verify that searching the original test file finds the exact marker in its saved encoding. Search the same bytes across the acquired reservation. Keep the marker out of filenames. Record the searched range, encoding and hit count. A readable stored path can serve as a positive control for locating the vault metadata.

The expected observation is a readable path and no copy of the unique payload marker. A short file signature can occur by chance or elsewhere on the disk. Marker absence alone does not establish encryption: pair it with authenticated readback, matching export hashes and the ciphertext-tampering test below. The encrypted format retains the on-disk magic `NTHFS1` and records version 3 separately.

## Automated software evidence

Build and run the disposable-image test suite:

```powershell
.\build.ps1 -IncludeTests
.\tests\run_tests.ps1
```

`test_encrypted_store.exe` creates a temporary NTHFS3 image and checks that the
raw image contains neither a known marker, a PDF header nor the password. It then
checks correct-password byte recovery, wrong-password rejection and AES-GCM
tamper detection. These software tests do not prove ATA/HPA hardware behaviour;
the GUI hardware lifecycle above supplies that separate evidence.

## Limits to state in the report

- Encryption makes content computationally unreadable without the password; it
  cannot guarantee that no future cryptanalytic or implementation flaw exists.
- Paths, sizes and other HPA metadata are not encrypted in v0.9.2; they are HMAC-authenticated.
- Plaintext source files, individual exported copies, application memory and
  Windows artefacts outside the HPA are outside raw-HPA encryption protection.
- Full-tree private 7z exports use an AES-256 inner archive and an AES-256 outer
  container with encrypted headers. Original names and contents require the password.
- An attacker can destroy or corrupt ciphertext even when they cannot decrypt it.
- Password recovery or reset is intentionally unavailable.
