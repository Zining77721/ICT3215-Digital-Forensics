[CmdletBinding(DefaultParameterSetName='Direct')]
param(
    [Parameter(Mandatory=$true,ParameterSetName='Direct')][ValidateRange(0,63)][int]$DiskNumber,
    [Parameter(Mandatory=$true,ParameterSetName='Direct')][ValidateRange(1,131071)][UInt64]$SizeMiB,
    [Parameter(Mandatory=$true,ParameterSetName='Direct')][ValidateNotNullOrEmpty()][string]$AtaSerial,
    [Parameter(Mandatory=$true,ParameterSetName='Image')][ValidateNotNullOrEmpty()][string]$ImagePath,
    [Parameter(Mandatory=$true)][ValidateNotNullOrEmpty()][string]$OutputPath
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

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
$errors = $null
$reader = $null
$archive = $null
$file = $null
$staged = $null
$ownsStaged = $false
try {
    Add-Type -AssemblyName System.IO.Compression
    $destination = [IO.Path]::GetFullPath($OutputPath)
    if ($PSCmdlet.ParameterSetName -eq 'Image') {
        $source = [IO.Path]::GetFullPath($ImagePath)
        if ($source.Equals($destination,[StringComparison]::OrdinalIgnoreCase)) {
            throw 'ZIP output cannot replace its source filesystem image.'
        }
        $arguments = @('export-stream',$source)
    } else {
        $arguments = @('--disk',"$DiskNumber",'--size-mib',"$SizeMiB",'--serial',$AtaSerial,'export-stream')
    }
    $backend = Join-Path $PSScriptRoot 'nothingthere-store.exe'
    if (!(Test-Path -LiteralPath $backend -PathType Leaf)) { throw 'The filesystem backend is missing.' }

    # Only a compressed staging archive is created. No extracted working folder
    # or uncompressed temporary file is written. Publish only after full success.
    $staged = $destination + '.' + [guid]::NewGuid().ToString('N') + '.partial'
    $file = [IO.FileStream]::new($staged,[IO.FileMode]::CreateNew,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
    $ownsStaged = $true
    $archive = [IO.Compression.ZipArchive]::new($file,[IO.Compression.ZipArchiveMode]::Create,$true,[Text.Encoding]::UTF8)
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $backend
    $info.Arguments = ($arguments | ForEach-Object { Quote-NativeArgument $_ }) -join ' '
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    if (!$process.Start()) { throw 'Could not start ZIP source reader.' }
    $errors = $process.StandardError.ReadToEndAsync()
    $reader = [IO.BinaryReader]::new($process.StandardOutput.BaseStream)
    if ([Text.Encoding]::ASCII.GetString($reader.ReadBytes(8)) -cne "NTHZIP1`0") {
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
        $entry = $archive.CreateEntry($name,[IO.Compression.CompressionLevel]::Optimal)
        try { $date = $epoch.AddSeconds($timestamp) } catch { $date = $minimumDate }
        if ($date -lt $minimumDate) { $date = $minimumDate }
        if ($date -gt $maximumDate) { $date = $maximumDate }
        $entry.LastWriteTime = $date
        if ($directory -eq 1) { $entry.ExternalAttributes = 16; $directories++; continue }
        $content = $entry.Open()
        try {
            [UInt64]$remaining = $length
            while ($remaining -gt 0) {
                $requested = [int][Math]::Min([UInt64]$buffer.Length,$remaining)
                $read = $reader.BaseStream.Read($buffer,0,$requested)
                if ($read -eq 0) { throw 'Incomplete ZIP file data.' }
                $content.Write($buffer,0,$read)
                $remaining -= [UInt64]$read
            }
        } finally { $content.Dispose() }
        $totalBytes += $length
        $files++
    }
    if ([Text.Encoding]::ASCII.GetString($reader.ReadBytes(8)) -cne "NTHDONE`0" -or
        $reader.BaseStream.ReadByte() -ne -1) { throw 'ZIP source verification did not complete.' }
    $process.WaitForExit()
    $diagnostics = $errors.GetAwaiter().GetResult()
    if ($diagnostics) { Write-Host $diagnostics.TrimEnd() }
    if ($process.ExitCode -ne 0) { throw "ZIP source reader failed ($($process.ExitCode))." }
    $archive.Dispose(); $archive = $null
    $file.Flush($true)
    $file.Dispose(); $file = $null
    if ([IO.File]::Exists($destination)) { [IO.File]::Replace($staged,$destination,[NullString]::Value) }
    else { [IO.File]::Move($staged,$destination) }
    $ownsStaged = $false
    Write-Host "ZIP EXPORT PASS - $files file(s), $directories folder(s), $totalBytes bytes of verified file data."
    Write-Host "Saved ZIP: $destination"
} catch {
    $failure = $_
    if ($process) {
        try { if (!$process.HasExited) { $process.Kill() }; $process.WaitForExit() } catch {}
        if ($errors) {
            try { $diagnostics = $errors.GetAwaiter().GetResult(); if ($diagnostics) { Write-Host $diagnostics.TrimEnd() } } catch {}
        }
    }
    Write-Error $failure -ErrorAction Continue
    exit 1
} finally {
    if ($reader) { $reader.Dispose() }
    if ($process) { $process.Dispose() }
    if ($archive) { try { $archive.Dispose() } catch {} }
    if ($file) { $file.Dispose() }
    if ($ownsStaged) { [IO.File]::Delete($staged) }
}
