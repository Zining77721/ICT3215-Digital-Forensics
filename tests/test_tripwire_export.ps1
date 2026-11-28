# Exercise the production export wrapper with the file-backed physical test backend.
# No physical disk command can be dispatched by this test executable.
param(
    [Parameter(Mandatory=$true)][string]$TestBackendExe,
    [Parameter(Mandatory=$true)][string]$ImagePath,
    [Parameter(Mandatory=$true)][string]$RuntimeDirectory,
    [Parameter(Mandatory=$true)][string]$FixtureDirectory
)
$ErrorActionPreference = 'Stop'
$runtime = Join-Path ([IO.Path]::GetFullPath($FixtureDirectory)) 'tripwire-export-runtime'
$backendDirectory = Join-Path $runtime 'bin'
New-Item -ItemType Directory -Path $backendDirectory -Force | Out-Null
Copy-Item -LiteralPath $TestBackendExe -Destination (Join-Path $backendDirectory 'nothingthere-store.exe')
Copy-Item -LiteralPath (Join-Path $RuntimeDirectory 'export_zip.ps1') -Destination $runtime
$libraryDirectory = Join-Path $runtime 'third_party\SharpZipLib'
New-Item -ItemType Directory -Path $libraryDirectory -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $RuntimeDirectory 'third_party\SharpZipLib\ICSharpCode.SharpZipLib.dll') -Destination $libraryDirectory
$destination = Join-Path $runtime 'existing.7z'
[IO.File]::WriteAllText($destination, 'Existing destination must survive the tripwire')
$destinationHash = (Get-FileHash -LiteralPath $destination).Hash
$imageHash = (Get-FileHash -LiteralPath $ImagePath).Hash
$previousRegion = [Environment]::GetEnvironmentVariable('NTH_TEST_TRIPWIRE_REGION', 'Process')
$previousPassword = [Environment]::GetEnvironmentVariable('NTH_VAULT_PASSWORD', 'Process')
$previousPreference = $ErrorActionPreference
try {
    [Environment]::SetEnvironmentVariable('NTH_TEST_TRIPWIRE_REGION', [IO.Path]::GetFullPath($ImagePath), 'Process')
    $ErrorActionPreference = 'Continue'
    $messages = 'Correct Horse Battery Staple 2026!' | & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned `
        -File (Join-Path $runtime 'export_zip.ps1') -DiskNumber 1 -SizeMiB 1 -AtaSerial FIXTURE `
        -OutputPath $destination -PasswordStdin 2>&1
    $code = $LASTEXITCODE
    [Environment]::SetEnvironmentVariable('NTH_VAULT_PASSWORD', 'Correct Horse Battery Staple 2026!', 'Process')
    $blockedMessages = & $TestBackendExe --disk 1 --size-mib 1 --serial FIXTURE list 2>&1
    $blockedCode = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $previousPreference
    [Environment]::SetEnvironmentVariable('NTH_TEST_TRIPWIRE_REGION', $previousRegion, 'Process')
    [Environment]::SetEnvironmentVariable('NTH_VAULT_PASSWORD', $previousPassword, 'Process')
}
if ($code -ne 72 -or ($messages | Out-String) -cnotmatch '(?m)^NTH_TRIPWIRE_ERASE\r?$') {
    throw "The private 7z wrapper lost the destructive tripwire event ($code): $messages"
}
if ((Get-FileHash -LiteralPath $destination).Hash -ne $destinationHash -or
    (Get-FileHash -LiteralPath $ImagePath).Hash -eq $imageHash -or
    @(Get-ChildItem -LiteralPath $runtime -Filter '*.staging').Count -or
    @(Get-ChildItem -LiteralPath $runtime -Filter '*.partial').Count) {
    throw 'The aborted export changed its destination, failed to persist disk markers or retained staging data.'
}
if ($blockedCode -ne 2 -or (@($blockedMessages | Where-Object { "$_" -ceq 'NTH_TRIPWIRE_ERASE_PENDING' }).Count -eq 0)) {
    throw "A fresh backend did not report the pending disk marker ($blockedCode): $blockedMessages"
}
Write-Host 'TRIPWIRE PRIVATE 7Z TEST PASSED - durable marker, fresh-process denial, destination preserved, staging removed'
