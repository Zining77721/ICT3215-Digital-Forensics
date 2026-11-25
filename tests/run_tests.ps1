param(
    [string]$BinaryDirectory = (Join-Path $PSScriptRoot '..'),
    [string]$TestBinaryDirectory = (Join-Path $PSScriptRoot 'bin')
)
$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'test_password_input.ps1')
& (Join-Path $PSScriptRoot 'test_store.ps1') -StoreExe (Join-Path $BinaryDirectory 'nothingthere-store.exe')
& (Join-Path $PSScriptRoot 'test_export_zip.ps1') -StoreExe (Join-Path $BinaryDirectory 'nothingthere-store.exe')
& powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File (Join-Path $PSScriptRoot 'test_workflow.ps1')
if ($LASTEXITCODE -ne 0) { throw 'Windows PowerShell workflow tests failed.' }
& (Join-Path $TestBinaryDirectory 'test_numeric_edit.exe')
if ($LASTEXITCODE -ne 0) { throw 'Numeric input tests failed.' }
& (Join-Path $TestBinaryDirectory 'test_gui_vault_session.exe')
if ($LASTEXITCODE -ne 0) { throw 'GUI vault session tests failed.' }
& (Join-Path $TestBinaryDirectory 'test_physical_session.exe')
if ($LASTEXITCODE -ne 0) { throw 'Physical session guard tests failed.' }
& (Join-Path $TestBinaryDirectory 'test_ata_transport.exe')
if ($LASTEXITCODE -ne 0) { throw 'ATA transport tests failed.' }
& (Join-Path $TestBinaryDirectory 'test_usb_cycle.exe')
if ($LASTEXITCODE -ne 0) { throw 'USB mapping tests failed.' }
& (Join-Path $TestBinaryDirectory 'test_zero_verify.exe')
if ($LASTEXITCODE -ne 0) { throw 'Zero verification tests failed.' }
$temporaryRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$testDirectory = [IO.Path]::GetFullPath((Join-Path $temporaryRoot ('nth-direct-' + [guid]::NewGuid())))
if (!$testDirectory.StartsWith($temporaryRoot, [StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid test directory' }
New-Item -ItemType Directory -Path $testDirectory | Out-Null
try {
    & (Join-Path $TestBinaryDirectory 'test_direct_store.exe') $testDirectory
    if ($LASTEXITCODE -ne 0) { throw 'Direct-region tests failed.' }
    & (Join-Path $TestBinaryDirectory 'test_store_allocation.exe') $testDirectory
    if ($LASTEXITCODE -ne 0) { throw 'Reusable allocation tests failed.' }
    & (Join-Path $TestBinaryDirectory 'test_encrypted_store.exe') $testDirectory
    if ($LASTEXITCODE -ne 0) { throw 'Encrypted store tests failed.' }
    & (Join-Path $PSScriptRoot 'test_tripwire_export.ps1') `
        -TestBackendExe (Join-Path $TestBinaryDirectory 'test_encrypted_store.exe') `
        -ImagePath (Join-Path $testDirectory 'encrypted-tripwire.nth') `
        -RuntimeDirectory $BinaryDirectory -FixtureDirectory $testDirectory
} finally {
    Remove-Item -LiteralPath $testDirectory -Recurse -Force
}
Write-Host 'ALL SOFTWARE TEST SUITES PASSED. Physical hardware lifecycle remains a separate acceptance test.'
