param([string]$StoreExe=(Join-Path $PSScriptRoot '..\nothingthere-store.exe'))
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zipScript=Join-Path (Split-Path -Parent ([IO.Path]::GetFullPath($StoreExe))) 'export_zip.ps1'
$temporaryRoot=[IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$testRoot=[IO.Path]::GetFullPath((Join-Path $temporaryRoot ('nth-zip-'+[guid]::NewGuid())))
if (!$testRoot.StartsWith($temporaryRoot,[StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid ZIP test directory' }

function Check($Condition,[string]$Message) { if (!$Condition) { throw $Message } }
function Invoke-Store {
    param([Parameter(ValueFromRemainingArguments=$true)][string[]]$Arguments)
    & $StoreExe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "ZIP fixture failed: $Arguments" }
}
function Invoke-Zip([string]$Image,[string]$Output,[bool]$Failure=$false) {
    $previousPreference=$ErrorActionPreference
    try {
        $ErrorActionPreference='Continue'
        $messages=& powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File $zipScript -ImagePath $Image -OutputPath $Output 2>&1
        $code=$LASTEXITCODE
    } finally { $ErrorActionPreference=$previousPreference }
    if ($Failure) { Check ($code -ne 0) 'Expected ZIP export failure' }
    elseif ($code -ne 0) { throw "ZIP export failed: $messages" }
}
function Check-Archive([string]$ArchivePath,$Expected) {
    $archive=[IO.Compression.ZipFile]::OpenRead($ArchivePath)
    try {
        Check ($archive.Entries.Count -eq $Expected.Count) 'ZIP contains missing or obsolete entries'
        foreach ($entry in $archive.Entries) {
            Check ($Expected.ContainsKey($entry.FullName)) "Unexpected ZIP path: $($entry.FullName)"
            $source=$Expected[$entry.FullName]
            if ($null -eq $source) {
                Check ($entry.FullName.EndsWith('/') -and $entry.Length -eq 0) 'Empty directory was not preserved'
                continue
            }
            $stream=$entry.Open()
            $sha=[Security.Cryptography.SHA256]::Create()
            try { $actual=([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-','') }
            finally { $sha.Dispose(); $stream.Dispose() }
            Check ($actual -eq (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash) "ZIP data mismatch: $($entry.FullName)"
            if ($entry.FullName -eq 'docs/renamed/read me.txt') {
                Check ($entry.CompressedLength -lt $entry.Length/4) 'ZIP content was not compressed'
            }
        }
    } finally { $archive.Dispose() }
}

New-Item -ItemType Directory -Path $testRoot | Out-Null
try {
    $image=Join-Path $testRoot 'source image.nth'
    $text=Join-Path $testRoot 'repeated.txt'
    $small=Join-Path $testRoot 'small.txt'
    $binary=Join-Path $testRoot 'binary.dat'
    $zero=Join-Path $testRoot 'zero.dat'
    [IO.File]::WriteAllText($text,('Compressed HPA export content. '+[Environment]::NewLine)*4096)
    [IO.File]::WriteAllText($small,'Original file content')
    $bytes=[byte[]]::new(1024)
    for ($index=0;$index -lt $bytes.Length;$index++) { $bytes[$index]=[byte]($index%256) }
    [IO.File]::WriteAllBytes($binary,$bytes)
    [IO.File]::WriteAllBytes($zero,[byte[]]::new(0))
    Invoke-Store create $image 4
    foreach ($directory in @('/docs','/docs/nested','/docs/nested/empty','/standalone-empty')) { Invoke-Store mkdir $image $directory }
    Invoke-Store put $image $small '/docs/nested/read me.txt'
    Invoke-Store put $image $text '/docs/nested/read me.txt'
    Invoke-Store put $image $binary /binary.dat
    Invoke-Store put $image $zero /zero.txt
    Invoke-Store put $image $small /gone.txt
    Invoke-Store delete $image /gone.txt
    Invoke-Store rename $image /docs/nested /docs/renamed
    $unicodePath='/docs/caf'+[char]0xe9+'.txt'
    Invoke-Store put $image $small $unicodePath
    $sourceHash=(Get-FileHash -LiteralPath $image -Algorithm SHA256).Hash
    $expected=@{'docs/'=$null; 'docs/renamed/'=$null; 'docs/renamed/empty/'=$null;
        'standalone-empty/'=$null; 'docs/renamed/read me.txt'=$text; 'binary.dat'=$binary; 'zero.txt'=$zero }
    $expected[$unicodePath.TrimStart('/')]=$small
    $output=Join-Path $testRoot ('all export '+[char]0xe9+'.zip')
    Invoke-Zip $image $output
    Check-Archive $output $expected
    # Replacing an existing destination also publishes a complete archive.
    Invoke-Zip $image $output
    Check-Archive $output $expected
    Check ((Get-FileHash -LiteralPath $image -Algorithm SHA256).Hash -eq $sourceHash) 'ZIP export modified its source filesystem'

    $emptyImage=Join-Path $testRoot 'empty.nth'
    $emptyZip=Join-Path $testRoot 'empty.zip'
    Invoke-Store create $emptyImage 1
    Invoke-Zip $emptyImage $emptyZip
    Check-Archive $emptyZip @{}
    Invoke-Zip $image $image $true
    Check ((Get-FileHash -LiteralPath $image -Algorithm SHA256).Hash -eq $sourceHash) 'ZIP output replaced the source image'

    $corrupt=Join-Path $testRoot 'corrupt.nth'
    Invoke-Store create $corrupt 1
    Invoke-Store mkdir $corrupt /docs
    Invoke-Store put $corrupt $small /docs/file.txt
    $file=[IO.File]::Open($corrupt,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
    try { $file.Position=4*512; $original=$file.ReadByte(); $file.Position=4*512; $file.WriteByte($original -bxor 90) }
    finally { $file.Dispose() }
    $corruptHash=(Get-FileHash -LiteralPath $corrupt -Algorithm SHA256).Hash
    $existing=Join-Path $testRoot 'keep.zip'
    [IO.File]::WriteAllText($existing,'Keep the existing destination')
    $existingHash=(Get-FileHash -LiteralPath $existing -Algorithm SHA256).Hash
    Invoke-Zip $corrupt $existing $true
    Check ((Get-FileHash -LiteralPath $existing -Algorithm SHA256).Hash -eq $existingHash) 'Failed export damaged the existing destination'
    $missing=Join-Path $testRoot 'must-not-exist.zip'
    Invoke-Zip $corrupt $missing $true
    Check (!(Test-Path -LiteralPath $missing)) 'Failed export published a partial ZIP'
    Check ((Get-FileHash -LiteralPath $corrupt -Algorithm SHA256).Hash -eq $corruptHash) 'Failed export modified its source'
    Check (@(Get-ChildItem -LiteralPath $testRoot -Filter '*.partial').Count -eq 0) 'ZIP export left a staging archive'
    Check (@(Get-ChildItem -LiteralPath $testRoot -Directory).Count -eq 0) 'ZIP export created an extracted working directory'
    Write-Host 'ALL ZIP EXPORT TESTS PASSED - compression, hierarchy, empty folders/files, Unicode, live versions, integrity and atomic failure handling'
} finally { Remove-Item -LiteralPath $testRoot -Recurse -Force }
