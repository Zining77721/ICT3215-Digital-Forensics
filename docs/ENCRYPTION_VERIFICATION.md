# NothingThere v0.7.3 encryption verification

This procedure demonstrates four separate claims:

1. a correct password recovers the original bytes;
2. a wrong password cannot open the vault;
3. raw HPA bytes do not contain a chosen plaintext marker or its file signature;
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
- Keep the normal Windows source file on another disk.
- If the HPA contains an older NTHFS1 vault, export anything needed and use
  **Erase & reclaim** first. Old vaults are not encrypted automatically.
- Record the selected PhysicalDrive number, ATA model and ATA serial shown by
  **Test ATA**. Stop if any identity differs from the disposable test disk.
- Choose a unique password of at least 12 printable English/ASCII characters. A longer multi-word
  passphrase is preferable. Losing it makes the data unrecoverable.

## Create and verify through the GUI

1. Run `NothingThereApp-v0.7.3.exe` as Administrator.
2. Select **Detect disks**, choose the disposable disk and select **Test ATA**.
   Save the PASS output with the ATA model and serial.
3. Choose the HPA size and run **Plan / shrink check**. Continue only after
   `PLAN VERDICT: READY`.
4. Select **Create vault**. Enter and confirm the new password. The create
   output must state `encryption: AES-256-GCM (password required)`.
5. Create a small test file on another disk containing a unique marker, for
   example `NTH-SECRET-7F4C19-DO-NOT-APPEAR-IN-RAW-HPA`. Import it. A PDF, PNG or
   ZIP is also useful because its normal header is easy to search.
6. Select **Verify stored files**. For an encrypted vault the success line must
   explicitly mention `metadata HMAC`, `AES-256-GCM tags`, and `CRC-32`.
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
10. Select **Open vault** again and enter the correct password. Verification,
    preview and export must succeed. Close and conceal again after the test.

## Raw-byte content test

Acquire the HPA or entire disposable disk using a forensic workflow that does
not modify the source. Work on the acquired image, not the physical disk. Search
the image for both the exact unique marker and the original file signature.

```powershell
$image = 'C:\evidence\disk-image.bin'
$bytes = [IO.File]::ReadAllBytes($image)
$marker = [Text.Encoding]::UTF8.GetBytes('NTH-SECRET-7F4C19-DO-NOT-APPEAR-IN-RAW-HPA')
$pdf = [Text.Encoding]::ASCII.GetBytes('%PDF-')

function Find-Bytes([byte[]]$Haystack, [byte[]]$Needle) {
    for ($i = 0; $i -le $Haystack.Length - $Needle.Length; $i++) {
        $match = $true
        for ($j = 0; $j -lt $Needle.Length; $j++) {
            if ($Haystack[$i + $j] -ne $Needle[$j]) { $match = $false; break }
        }
        if ($match) { return $i }
    }
    return -1
}

"marker offset: $(Find-Bytes $bytes $marker)"
"PDF signature offset: $(Find-Bytes $bytes $pdf)"
```

Both results should be `-1` for a marker/signature that exists only inside the
encrypted vault. A hex editor should show high-entropy ciphertext at allocated
file sectors. Seeing `NTHFS1`, paths or size values is expected and does not mean
the content was decrypted.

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
- Paths, sizes and other HPA metadata are not encrypted in v0.7.3; they are HMAC-authenticated.
- Plaintext source files, individual exported copies, application memory and
  Windows artefacts outside the HPA are outside raw-HPA encryption protection.
- Full-tree private 7z exports use an AES-256 inner archive and an AES-256 outer
  container with encrypted headers. Original names and contents require the password.
- An attacker can destroy or corrupt ciphertext even when they cannot decrypt it.
- Password recovery or reset is intentionally unavailable.
