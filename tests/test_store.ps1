param(
    [string]$StoreExe = (Join-Path $PSScriptRoot '..\bin\nothingthere-store.exe')
)

$ErrorActionPreference = 'Stop'
$testRoot = Join-Path ([System.IO.Path]::GetTempPath()) ('nothingthere-store-test-' + [guid]::NewGuid())
$resolvedTemp = [System.IO.Path]::GetFullPath([System.IO.Path]::GetTempPath())
$resolvedTest = [System.IO.Path]::GetFullPath($testRoot)
if (-not $resolvedTest.StartsWith($resolvedTemp, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw 'Refusing to create a test directory outside the system temporary directory.'
}

function Invoke-Store {
    param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Arguments)
    & $StoreExe @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "nothingthere-store failed with exit code ${LASTEXITCODE}: $Arguments"
    }
}

New-Item -ItemType Directory -Path $testRoot | Out-Null
try {
    $image = Join-Path $testRoot 'store.nth'
    $source = Join-Path $testRoot 'known.txt'
    $exported = Join-Path $testRoot 'exported.txt'
    [System.IO.File]::WriteAllText($source, "NothingThere known test file`r`nLine 2`r`n")

    Invoke-Store create $image 4
    $createdHash = (Get-FileHash -LiteralPath $image).Hash
    foreach ($removed in @('create-tripwire','simulate-tripwire')) {
        foreach ($target in @($image, (Join-Path $testRoot 'missing.nth'))) {
            $info = [Diagnostics.ProcessStartInfo]::new($StoreExe, ('{0} "{1}" /bait.txt' -f $removed,$target))
            $info.UseShellExecute = $false
            $info.CreateNoWindow = $true
            $info.RedirectStandardOutput = $true
            $info.RedirectStandardError = $true
            $process = [Diagnostics.Process]::Start($info)
            try {
                $stdout = $process.StandardOutput.ReadToEnd()
                $stderr = $process.StandardError.ReadToEnd()
                $process.WaitForExit()
                if ($process.ExitCode -ne 1 -or $stderr -notmatch '^Unknown command\.' -or $stdout) {
                    throw 'A removed demo command was accepted or reached the vault reader.'
                }
            } finally { $process.Dispose() }
        }
    }
    if ((Get-FileHash -LiteralPath $image).Hash -ne $createdHash) { throw 'A removed demo command changed the vault.' }
    Write-Host 'REMOVED DEMO COMMAND TESTS PASSED - rejected before target access; no vault changes'
    Invoke-Store mkdir $image /documents
    Invoke-Store put $image $source /documents/known.txt
    Invoke-Store list $image
    Invoke-Store verify $image
    $preview = (& $StoreExe show $image /documents/known.txt | Out-String)
    if ($LASTEXITCODE -ne 0 -or
        $preview -notmatch 'TEXT PREVIEW: /documents/known.txt' -or
        $preview -notmatch 'NothingThere known test file' -or
        $preview -notmatch 'CRC-32 verified') {
        throw 'Verified text preview did not return the expected content and markers.'
    }
    Write-Host 'TEXT PREVIEW TEST PASSED - CRC-verified content was displayed'
    Invoke-Store get $image /documents/known.txt $exported

    $sourceHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $source).Hash
    $exportHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $exported).Hash
    if ($sourceHash -ne $exportHash) {
        throw "Import/export SHA-256 mismatch: $sourceHash != $exportHash"
    }

    $corruptImage = Join-Path $testRoot 'corrupt.nth'
    Copy-Item -LiteralPath $image -Destination $corruptImage
    $stream = [System.IO.File]::Open($corruptImage, [System.IO.FileMode]::Open,
        [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
    try {
        # This small v2 fixture keeps its metadata inline; file data starts at sector 2.
        $stream.Position = 2 * 512
        $originalByte = $stream.ReadByte()
        $stream.Position = 2 * 512
        $stream.WriteByte($originalByte -bxor 0x5A)
        $stream.Flush()
    }
    finally {
        $stream.Dispose()
    }
    & $StoreExe verify $corruptImage
    if ($LASTEXITCODE -eq 0) {
        throw 'Corruption test unexpectedly passed.'
    }
    Write-Host 'CORRUPTION TEST PASSED - modified file data was rejected'

    $editorHeader = (& $StoreExe edit-text $image /documents/known.txt | Select-String '^NTH_EDIT_TEXT (\d+) (\d+)$')
    if ($LASTEXITCODE -ne 0 -or !$editorHeader) { throw 'Missing verified editor response.' }
    $originalCrc = $editorHeader.Matches[0].Groups[1].Value
    $draft = [Text.Encoding]::UTF8.GetBytes("Edited text`nwithout trailing newline")
    function Save-TestDraft([string]$crc, [int]$length, [byte[]]$bytes) {
        $info = [Diagnostics.ProcessStartInfo]::new($StoreExe, ('save-text "{0}" /documents/known.txt {1} {2}' -f $image,$crc,$length))
        $info.UseShellExecute = $false
        $info.RedirectStandardInput = $true
        $process = [Diagnostics.Process]::Start($info)
        try {
            $process.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length)
            $process.StandardInput.BaseStream.Close()
            $process.WaitForExit()
            return $process.ExitCode
        } finally { $process.Dispose() }
    }
    if ((Save-TestDraft $originalCrc ($draft.Length + 1) $draft) -eq 0) { throw 'Truncated draft published.' }
    if ((Save-TestDraft $originalCrc $draft.Length $draft) -ne 0) { throw 'Verified edit did not save.' }
    if ((Save-TestDraft $originalCrc 0 ([byte[]]@())) -eq 0) { throw 'Stale edit replaced a newer version.' }
    Invoke-Store get $image /documents/known.txt $exported
    if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($exported)) -ne [Convert]::ToBase64String($draft)) {
        throw 'Edited content did not round-trip byte for byte.'
    }
    $newHeader = (& $StoreExe edit-text $image /documents/known.txt | Select-String '^NTH_EDIT_TEXT (\d+) (\d+)$')
    if ((Save-TestDraft $newHeader.Matches[0].Groups[1].Value 0 ([byte[]]@())) -ne 0) { throw 'Saving empty text failed.' }
    Invoke-Store get $image /documents/known.txt $exported
    if ((Get-Item -LiteralPath $exported).Length -ne 0) { throw 'Empty edit did not replace the file.' }

    Invoke-Store rename $image /documents/known.txt /documents/renamed.txt
    Invoke-Store verify $image
    Invoke-Store delete $image /documents/renamed.txt
    Invoke-Store delete $image /documents
    Invoke-Store verify $image

    $batchImage = Join-Path $testRoot 'batch.nth'
    $batchSource = Join-Path $testRoot 'batch.bin'
    Invoke-Store create $batchImage 1
    $batchBefore = (Get-FileHash -LiteralPath $batchImage).Hash
    [IO.File]::WriteAllBytes($batchSource, [byte[]]::new(600000))
    & $StoreExe put-many $batchImage $batchSource /first.bin $batchSource /second.pdf
    if ($LASTEXITCODE -eq 0 -or (Get-FileHash -LiteralPath $batchImage).Hash -ne $batchBefore) {
        throw 'Oversized batch was accepted or partially written.'
    }
    Invoke-Store put-many $batchImage $source /first.bin $source /second.pdf
    Invoke-Store get $batchImage /first.bin $exported
    if ((Get-FileHash -LiteralPath $exported).Hash -ne $sourceHash) { throw 'First batch file changed.' }
    Invoke-Store get $batchImage /second.pdf $exported
    if ((Get-FileHash -LiteralPath $exported).Hash -ne $sourceHash) { throw 'Second batch file changed.' }
    Invoke-Store verify $batchImage

    Write-Host "ALL STORE TESTS PASSED - SHA-256 $sourceHash"
}
finally {
    if (Test-Path -LiteralPath $resolvedTest) {
        Remove-Item -LiteralPath $resolvedTest -Recurse -Force
    }
}
