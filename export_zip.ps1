[CmdletBinding(DefaultParameterSetName='Direct')]
param(
    [Parameter(Mandatory=$true,ParameterSetName='Direct')][ValidateRange(0,63)][int]$DiskNumber,
    [Parameter(Mandatory=$true,ParameterSetName='Direct')][ValidateRange(1,131071)][UInt64]$SizeMiB,
    [Parameter(Mandatory=$true,ParameterSetName='Direct')][ValidateNotNullOrEmpty()][string]$AtaSerial,
    [Parameter(Mandatory=$true,ParameterSetName='Image')][ValidateNotNullOrEmpty()][string]$ImagePath,
    [Parameter(Mandatory=$true)][ValidateNotNullOrEmpty()][string]$OutputPath,
    [switch]$PasswordStdin,
    [switch]$ArchivePasswordStdin
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$vaultPassword = ''
$legacyNoPassword = $false
if ($PasswordStdin) {
    $vaultPassword = [Console]::In.ReadLine()
    if ([string]::IsNullOrEmpty($vaultPassword)) { $legacyNoPassword = $true }
    elseif ($vaultPassword.Length -lt 12 -or $vaultPassword.Length -gt 128) {
        throw 'A valid encrypted-vault password is required.'
    }
}
$archivePassword = ''
if ($ArchivePasswordStdin) {
    $archivePassword = [Console]::In.ReadLine()
    if ([string]::IsNullOrEmpty($archivePassword) -or $archivePassword.Length -lt 12 -or
        $archivePassword.Length -gt 128) { throw 'A ZIP password of 12 to 128 characters is required.' }
} elseif ($PSCmdlet.ParameterSetName -eq 'Direct') {
    $archivePassword = $vaultPassword
}

function Quote-NativeArgument([string]$Value) {
    $quoted = [Text.StringBuilder]::new()
    [void]$quoted.Append([char]34)
    $slashes = 0
    foreach ($character in $Value.ToCharArray()) {
        if ($character -eq [char]92) { $slashes++; continue }
        if ($character -eq [char]34) {
            [void]$quoted.Append([char]92, 2*$slashes+1)
        } else { [void]$quoted.Append([char]92, $slashes) }
        [void]$quoted.Append($character)
        $slashes = 0
    }
    [void]$quoted.Append([char]92, 2*$slashes)
    [void]$quoted.Append([char]34)
    return $quoted.ToString()
}

$process = $null
$archiver = $null
$errors = $null
$reader = $null
$archive = $null
$file = $null
$stagingRoot = $null
$innerZip = $null
$outerStaged = $null
$ownsStaged = $false
$ownsStagingRoot = $false
try {
    $zipLibrary = Join-Path $PSScriptRoot 'third_party\SharpZipLib\ICSharpCode.SharpZipLib.dll'
    if (!(Test-Path -LiteralPath $zipLibrary -PathType Leaf)) { throw 'The AES ZIP library is missing.' }
    [void][Reflection.Assembly]::LoadFrom($zipLibrary)
    $destination = [IO.Path]::GetFullPath($OutputPath)
    if ([string]::IsNullOrEmpty($archivePassword)) {
        throw 'Private 7z export requires a password. A blank-password legacy vault cannot create a protected archive.'
    }
    if ($PSCmdlet.ParameterSetName -eq 'Image') {
        $source = [IO.Path]::GetFullPath($ImagePath)
        if ($source.Equals($destination,[StringComparison]::OrdinalIgnoreCase)) {
            throw 'ZIP output cannot replace its source filesystem image.'
        }
        $arguments = @('export-stream',$source)
    } else {
        $arguments = @('--disk',"$DiskNumber",'--size-mib',"$SizeMiB",'--serial',$AtaSerial,'export-stream')
        if ($legacyNoPassword) { $arguments = @('--legacy-no-password') + $arguments }
    }
    $backend = Join-Path $PSScriptRoot 'nothingthere-store.exe'
    if (!(Test-Path -LiteralPath $backend -PathType Leaf)) { throw 'The filesystem backend is missing.' }

    # The inner ZIP is already AES-256 encrypted. It is wrapped in a 7z AES-256
    # container with encrypted headers, so original names and data are both hidden.
    # No plaintext working files or extracted directory are written.
    $identifier = [guid]::NewGuid().ToString('N')
    $stagingRoot = $destination + '.' + $identifier + '.staging'
    [IO.Directory]::CreateDirectory($stagingRoot) | Out-Null
    $ownsStagingRoot = $true
    $innerZip = Join-Path $stagingRoot 'Protected contents.zip'
    $outerStaged = $destination + '.' + $identifier + '.partial'
    $file = [IO.FileStream]::new($innerZip,[IO.FileMode]::CreateNew,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
    $ownsStaged = $true
    $archive = [ICSharpCode.SharpZipLib.Zip.ZipOutputStream]::new($file)
    $archive.IsStreamOwner = $false
    $archive.UseZip64 = [ICSharpCode.SharpZipLib.Zip.UseZip64]::Dynamic
    $archive.SetLevel(9)
    if (![string]::IsNullOrEmpty($archivePassword)) { $archive.Password = $archivePassword }
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $backend
    $info.Arguments = ($arguments | ForEach-Object { Quote-NativeArgument $_ }) -join ' '
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    if (![string]::IsNullOrEmpty($vaultPassword)) { $info.EnvironmentVariables['NTH_VAULT_PASSWORD'] = $vaultPassword }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    if (!$process.Start()) { throw 'Could not start ZIP source reader.' }
    $errors = $process.StandardError.ReadToEndAsync()
    $reader = [IO.BinaryReader]::new($process.StandardOutput.BaseStream)
    $streamHeader = $reader.ReadBytes(8)
    if ([Text.Encoding]::ASCII.GetString($streamHeader) -cne "NTHZIP1`0") {
        # The backend can refuse the export before emitting any archive data.
        if (!$streamHeader.Length) { $null = $process.WaitForExit(2000) }
        throw 'The filesystem backend did not return a valid export stream.'
    }
    $count = $reader.ReadUInt64()
    if ($count -gt [uint32]::MaxValue) { throw 'Invalid ZIP entry count.' }
    $strictUtf8 = [Text.UTF8Encoding]::new($false,$true)
    $buffer = [byte[]]::new(65536)
    $epoch = [DateTimeOffset]::new(1970,1,1,0,0,0,[TimeSpan]::Zero)
    $minimumDate = [DateTimeOffset]::new(1980,1,1,0,0,0,[TimeSpan]::Zero)
    $maximumDate = [DateTimeOffset]::new(2107,12,31,23,59,58,[TimeSpan]::Zero)
    $files = 0
    $directories = 0
    [UInt64]$totalBytes = 0
    for ([UInt64]$index=0; $index -lt $count; $index++) {
        $nameLength = $reader.ReadUInt32()
        $directory = $reader.ReadUInt32()
        $length = $reader.ReadUInt64()
        $timestamp = $reader.ReadInt64()
        if ($nameLength -lt 1 -or $nameLength -gt 456 -or $directory -gt 1 -or
            ($directory -eq 1 -and $length -ne 0)) { throw 'Invalid ZIP entry metadata.' }
        $nameBytes = $reader.ReadBytes([int]$nameLength)
        if ($nameBytes.Length -ne $nameLength) { throw 'Incomplete ZIP entry name.' }
        # Match the GUI's UTF-8/legacy Windows-code-page name decoding.
        try { $name = $strictUtf8.GetString($nameBytes) }
        catch [Text.DecoderFallbackException] { $name = [Text.Encoding]::Default.GetString($nameBytes) }
        $parts = $name.TrimEnd('/').Split('/')
        if ($name.StartsWith('/') -or $name.Contains('\') -or $name.Contains([char]0) -or
            $name -match '^[A-Za-z]:' -or @($parts | Where-Object { $_ -in @('','.','..') }).Count -gt 0 -or
            ($directory -eq 1) -ne $name.EndsWith('/')) { throw 'Unsafe or invalid ZIP entry path.' }
        $entry = [ICSharpCode.SharpZipLib.Zip.ZipEntry]::new($name)
        $entry.IsUnicodeText = $true
        try { $date = $epoch.AddSeconds($timestamp) } catch { $date = $minimumDate }
        if ($date -lt $minimumDate) { $date = $minimumDate }
        if ($date -gt $maximumDate) { $date = $maximumDate }
        $entry.DateTime = $date.UtcDateTime
        $entry.Size = [Int64]$length
        if ($directory -eq 0 -and ![string]::IsNullOrEmpty($archivePassword)) { $entry.AESKeySize = 256 }
        $archive.PutNextEntry($entry)
        [UInt64]$remaining = $length
        while ($remaining -gt 0) {
            $requested = [int][Math]::Min([UInt64]$buffer.Length,$remaining)
            $read = $reader.BaseStream.Read($buffer,0,$requested)
            if ($read -eq 0) { throw 'Incomplete ZIP file data.' }
            $archive.Write($buffer,0,$read)
            $remaining -= [UInt64]$read
        }
        $archive.CloseEntry()
        if ($directory -eq 1) { $directories++; continue }
        $totalBytes += $length
        $files++
    }
    if ([Text.Encoding]::ASCII.GetString($reader.ReadBytes(8)) -cne "NTHDONE`0" -or
        $reader.BaseStream.ReadByte() -ne -1) { throw 'ZIP source verification did not complete.' }
    $process.WaitForExit()
    $diagnostics = $errors.GetAwaiter().GetResult()
    if ($diagnostics) { Write-Host $diagnostics.TrimEnd() }
    if ($process.ExitCode -ne 0) { throw "ZIP source reader failed ($($process.ExitCode))." }
    $archive.Finish()
    $archive.Dispose(); $archive = $null
    $file.Flush($true)
    $file.Dispose(); $file = $null
    $sevenZip = Join-Path $PSScriptRoot 'third_party\7-Zip\7z.exe'
    $sevenZipLibrary = Join-Path $PSScriptRoot 'third_party\7-Zip\7z.dll'
    if (!(Test-Path -LiteralPath $sevenZip -PathType Leaf) -or
        !(Test-Path -LiteralPath $sevenZipLibrary -PathType Leaf)) {
        throw 'The private 7z archiver is missing.'
    }
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $sevenZip
    $info.WorkingDirectory = $stagingRoot
    $info.Arguments = (@('a',$outerStaged,'Protected contents.zip','-t7z','-mx=9','-mhe=on','-p','-y','-bd','-bb0') |
        ForEach-Object { Quote-NativeArgument $_ }) -join ' '
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $archiver = [Diagnostics.Process]::new()
    $archiver.StartInfo = $info
    if (!$archiver.Start()) { throw 'Could not start private 7z writer.' }
    $archiveOutput = $archiver.StandardOutput.ReadToEndAsync()
    $archiveErrors = $archiver.StandardError.ReadToEndAsync()
    $archiver.StandardInput.WriteLine($archivePassword)
    $archiver.StandardInput.Close()
    $archiver.WaitForExit()
    $sevenZipOutput = $archiveOutput.GetAwaiter().GetResult()
    $sevenZipErrors = $archiveErrors.GetAwaiter().GetResult()
    if ($archiver.ExitCode -ne 0) {
        if ($sevenZipOutput) { Write-Host $sevenZipOutput.TrimEnd() }
        if ($sevenZipErrors) { Write-Host $sevenZipErrors.TrimEnd() }
        throw "Private 7z writer failed ($($archiver.ExitCode))."
    }
    if (![IO.File]::Exists($outerStaged) -or [IO.FileInfo]::new($outerStaged).Length -lt 32) {
        throw 'Private 7z writer did not produce a complete archive.'
    }
    if ([IO.File]::Exists($destination)) { [IO.File]::Replace($outerStaged,$destination,[NullString]::Value) }
    else { [IO.File]::Move($outerStaged,$destination) }
    $ownsStaged = $false
    Write-Host "PRIVATE 7Z EXPORT PASS - $files file(s), $directories folder(s), $totalBytes bytes of verified file data."
    Write-Host 'Protection: encrypted 7z header and encrypted inner ZIP; original names and contents require the vault password.'
    Write-Host "Saved 7z: $destination"
} catch {
    $failure = $_
    $tripwireTriggered = $false
    if ($process) {
        try { if (!$process.HasExited) { $process.Kill() }; $process.WaitForExit() } catch {}
        if ($errors) {
            try {
                $diagnostics = $errors.GetAwaiter().GetResult()
                if ($diagnostics) { Write-Host $diagnostics.TrimEnd() }
                $tripwireTriggered = $process.ExitCode -eq 72 -and $diagnostics -match '(?m)^NTH_TRIPWIRE_LOCK [0-9]+\r?$'
            } catch {}
        }
    }
    if ($archiver) {
        try { if (!$archiver.HasExited) { $archiver.Kill() }; $archiver.WaitForExit() } catch {}
    }
    Write-Error $failure -ErrorAction Continue
    if ($tripwireTriggered) { exit 72 }
    exit 1
} finally {
    $vaultPassword = ''
    $archivePassword = ''
    if ($reader) { $reader.Dispose() }
    if ($process) { $process.Dispose() }
    if ($archiver) { $archiver.Dispose() }
    if ($archive) { try { $archive.Dispose() } catch {} }
    if ($file) { $file.Dispose() }
    if ($ownsStaged -and $outerStaged) { [IO.File]::Delete($outerStaged) }
    if ($ownsStagingRoot -and $stagingRoot -and [IO.Directory]::Exists($stagingRoot)) {
        [IO.Directory]::Delete($stagingRoot,$true)
    }
}
