param(
    [string]$OutputDirectory = $PSScriptRoot,
    [switch]$IncludeTests,
    [string]$TestOutputDirectory = (Join-Path $PSScriptRoot 'tests\bin')
)
$ErrorActionPreference = 'Stop'
$appExecutable = 'NothingThere.exe'

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'Visual Studio Installer vswhere.exe was not found.'
}
$installation = (& $vswhere -latest -products '*' `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath | Select-Object -First 1)
if (-not $installation) {
    throw 'Visual Studio C++ build tools were not found.'
}
$vcvars = Join-Path $installation 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path -LiteralPath $vcvars)) {
    throw "vcvars64.bat was not found under $installation"
}

$OutputDirectory = [System.IO.Path]::GetFullPath($OutputDirectory)
$backendDirectory = Join-Path $OutputDirectory 'bin'
New-Item -ItemType Directory -Path $backendDirectory -Force | Out-Null
Push-Location $PSScriptRoot
try {
    $build = 'call "{0}" >nul && rc /nologo /fo nothingthere.res src\nothingthere.rc && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 src\ata_reader_test.cpp /Fe:"{1}\nothingthere-ata.exe" && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 src\nothingthere_store.cpp /Fe:"{1}\nothingthere-store.exe" && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 src\nothingthere_gui.cpp nothingthere.res /Fe:"{2}\{3}" /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:"level=''requireAdministrator'' uiAccess=''false''" user32.lib gdi32.lib advapi32.lib comctl32.lib comdlg32.lib shell32.lib bcrypt.lib' -f $vcvars, $backendDirectory, $OutputDirectory, $appExecutable
    & cmd.exe /d /c $build
    if ($LASTEXITCODE -ne 0) {
        throw "C++ build failed with exit code $LASTEXITCODE."
    }
    if ($IncludeTests) {
        $TestOutputDirectory = [System.IO.Path]::GetFullPath($TestOutputDirectory)
        New-Item -ItemType Directory -Path $TestOutputDirectory -Force | Out-Null
        $testBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 tests\test_direct_store.cpp /Fe:"{1}\test_direct_store.exe"' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $testBuild
        if ($LASTEXITCODE -ne 0) { throw 'Direct-region test build failed.' }
        Remove-Item -LiteralPath '.\test_direct_store.obj' -ErrorAction SilentlyContinue
        $allocationBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 tests\test_store_allocation.cpp /Fe:"{1}\test_store_allocation.exe"' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $allocationBuild
        if ($LASTEXITCODE -ne 0) { throw 'Reusable allocation test build failed.' }
        Remove-Item -LiteralPath '.\test_store_allocation.obj' -ErrorAction SilentlyContinue
        $inputBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 tests\test_numeric_edit.cpp /Fe:"{1}\test_numeric_edit.exe" /link user32.lib comctl32.lib' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $inputBuild
        if ($LASTEXITCODE -ne 0) { throw 'Numeric input test build failed.' }
        Remove-Item -LiteralPath '.\test_numeric_edit.obj' -ErrorAction SilentlyContinue
        $sessionBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 tests\test_gui_vault_session.cpp nothingthere.res /Fe:"{1}\test_gui_vault_session.exe" /link /SUBSYSTEM:CONSOLE user32.lib gdi32.lib advapi32.lib comctl32.lib comdlg32.lib shell32.lib' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $sessionBuild
        if ($LASTEXITCODE -ne 0) { throw 'GUI vault session test build failed.' }
        Remove-Item -LiteralPath '.\test_gui_vault_session.obj' -ErrorAction SilentlyContinue
        $physicalBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 tests\test_physical_session.cpp /Fe:"{1}\test_physical_session.exe"' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $physicalBuild
        if ($LASTEXITCODE -ne 0) { throw 'Physical session guard test build failed.' }
        Remove-Item -LiteralPath '.\test_physical_session.obj' -ErrorAction SilentlyContinue
        $ataBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 tests\test_ata_transport.cpp /Fe:"{1}\test_ata_transport.exe"' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $ataBuild
        if ($LASTEXITCODE -ne 0) { throw 'ATA transport test build failed.' }
        Remove-Item -LiteralPath '.\test_ata_transport.obj' -ErrorAction SilentlyContinue
        $usbBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 tests\test_usb_cycle.cpp /Fe:"{1}\test_usb_cycle.exe"' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $usbBuild
        if ($LASTEXITCODE -ne 0) { throw 'USB cycle test build failed.' }
        Remove-Item -LiteralPath '.\test_usb_cycle.obj' -ErrorAction SilentlyContinue
        $zeroBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 tests\test_zero_verify.cpp /Fe:"{1}\test_zero_verify.exe"' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $zeroBuild
        if ($LASTEXITCODE -ne 0) { throw 'Zero verification test build failed.' }
        Remove-Item -LiteralPath '.\test_zero_verify.obj' -ErrorAction SilentlyContinue
        $cryptoBuild = 'call "{0}" >nul && cl /nologo /utf-8 /std:c++17 /EHsc /MT /W4 /wd4505 tests\test_encrypted_store.cpp /Fe:"{1}\test_encrypted_store.exe"' -f $vcvars, $TestOutputDirectory
        & cmd.exe /d /c $cryptoBuild
        if ($LASTEXITCODE -ne 0) { throw 'Encrypted store test build failed.' }
        Remove-Item -LiteralPath '.\test_encrypted_store.obj' -ErrorAction SilentlyContinue
    }
    Remove-Item -LiteralPath '.\ata_reader_test.obj' -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath '.\nothingthere_store.obj' -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath '.\nothingthere_gui.obj' -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath '.\nothingthere.res' -ErrorAction SilentlyContinue
    if ($OutputDirectory.TrimEnd('\') -ne $PSScriptRoot.TrimEnd('\')) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'disk_workflow.ps1') -Destination $OutputDirectory -Force
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'export_zip.ps1') -Destination $OutputDirectory -Force
        $zipDependency = Join-Path $OutputDirectory 'third_party\SharpZipLib'
        New-Item -ItemType Directory -Path $zipDependency -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'third_party\SharpZipLib\ICSharpCode.SharpZipLib.dll') -Destination $zipDependency -Force
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'third_party\SharpZipLib\LICENSE.txt') -Destination $zipDependency -Force
        $sevenZipDependency = Join-Path $OutputDirectory 'third_party\7-Zip'
        New-Item -ItemType Directory -Path $sevenZipDependency -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'third_party\7-Zip\7z.exe') -Destination $sevenZipDependency -Force
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'third_party\7-Zip\7z.dll') -Destination $sevenZipDependency -Force
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'third_party\7-Zip\License.txt') -Destination $sevenZipDependency -Force
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'third_party\7-Zip\readme.txt') -Destination $sevenZipDependency -Force
    }
    Write-Host "Build complete: $OutputDirectory\$appExecutable"
}
finally {
    Pop-Location
}
