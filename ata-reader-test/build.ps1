$ErrorActionPreference = 'Stop'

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

Push-Location $PSScriptRoot
try {
    $build = 'call "{0}" >nul && rc /nologo /fo nothingthere.res nothingthere.rc && cl /nologo /utf-8 /std:c++17 /EHsc /W4 ata_reader_test.cpp /Fe:nothingthere.exe && cl /nologo /utf-8 /std:c++17 /EHsc /W4 nothingthere_store.cpp /Fe:nothingthere-store.exe && cl /nologo /utf-8 /std:c++17 /EHsc /W4 nothingthere_gui.cpp nothingthere.res /Fe:NothingThereApp-v0.3.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:"level=''requireAdministrator'' uiAccess=''false''" user32.lib gdi32.lib advapi32.lib comctl32.lib comdlg32.lib shell32.lib' -f $vcvars
    & cmd.exe /d /c $build
    if ($LASTEXITCODE -ne 0) {
        throw "C++ build failed with exit code $LASTEXITCODE."
    }
    Remove-Item -LiteralPath '.\ata_reader_test.obj' -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath '.\nothingthere_store.obj' -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath '.\nothingthere_gui.obj' -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath '.\nothingthere.res' -ErrorAction SilentlyContinue
    Write-Host 'Build complete: NothingThereApp-v0.3.exe, nothingthere.exe and nothingthere-store.exe'
}
finally {
    Pop-Location
}
