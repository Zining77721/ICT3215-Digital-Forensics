param([string]$StoreExe=(Join-Path $PSScriptRoot '..\nothingthere-store.exe'))
$ErrorActionPreference='Stop'
$zipScript=Join-Path (Split-Path -Parent ([IO.Path]::GetFullPath($StoreExe))) 'export_zip.ps1'
$zipLibrary=Join-Path (Split-Path -Parent ([IO.Path]::GetFullPath($StoreExe))) 'third_party\SharpZipLib\ICSharpCode.SharpZipLib.dll'
$sevenZip=Join-Path (Split-Path -Parent ([IO.Path]::GetFullPath($StoreExe))) 'third_party\7-Zip\7z.exe'
[void][Reflection.Assembly]::LoadFrom($zipLibrary)
$temporaryRoot=[IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$testRoot=[IO.Path]::GetFullPath((Join-Path $temporaryRoot ('nth-zip-'+[guid]::NewGuid())))
if (!$testRoot.StartsWith($temporaryRoot,[StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid ZIP test directory' }

function Check($Condition,[string]$Message) { if (!$Condition) { throw $Message } }
function Invoke-Store {
    param([Parameter(ValueFromRemainingArguments=$true)][string[]]$Arguments)
    & $StoreExe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "ZIP fixture failed: $Arguments" }
}
function Invoke-Private7z([string]$Image,[string]$Output,[string]$Password,[bool]$Failure=$false) {
    $previousPreference=$ErrorActionPreference
    try {
        $ErrorActionPreference='Continue'
        $messages=$Password | & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File $zipScript `
            -ImagePath $Image -OutputPath $Output -ArchivePasswordStdin 2>&1
        $code=$LASTEXITCODE
    } finally { $ErrorActionPreference=$previousPreference }
    if ($Failure) { Check ($code -ne 0) 'Expected private 7z export failure' }
    elseif ($code -ne 0) { throw "Private 7z export failed: $messages" }
}
function Check-EncryptedArchive([string]$ArchivePath,$Expected,[string]$Password) {
    $file=[IO.File]::OpenRead($ArchivePath)
    $archive=[ICSharpCode.SharpZipLib.Zip.ZipFile]::new($file)
    $archive.IsStreamOwner=$false
    $archive.Password=$Password
    try {
        Check ($archive.Count -eq $Expected.Count) 'Encrypted ZIP contains missing or obsolete entries'
        foreach ($entry in $archive) {
            Check ($Expected.ContainsKey($entry.Name)) "Unexpected encrypted ZIP path: $($entry.Name)"
            $source=$Expected[$entry.Name]
            if ($null -eq $source) {
                Check ($entry.IsDirectory -and $entry.Size -eq 0) 'Encrypted ZIP did not preserve an empty directory'
                continue
            }
            Check ($entry.IsCrypted -and $entry.AESKeySize -eq 256) "ZIP entry is not AES-256 encrypted: $($entry.Name)"
            $stream=$archive.GetInputStream($entry)
            $sha=[Security.Cryptography.SHA256]::Create()
            try { $actual=([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-','') }
            finally { $sha.Dispose(); $stream.Dispose() }
            Check ($actual -eq (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash) "Encrypted ZIP data mismatch: $($entry.Name)"
        }
    } finally { $archive.Dispose(); $file.Dispose() }
}
function Check-WrongPasswordRejected([string]$ArchivePath,[string]$WrongPassword) {
    $file=[IO.File]::OpenRead($ArchivePath)
    $archive=[ICSharpCode.SharpZipLib.Zip.ZipFile]::new($file)
    $archive.IsStreamOwner=$false
    $archive.Password=$WrongPassword
    $stream=$null
    $rejected=$false
    try {
        $entry=@($archive | Where-Object { $_.IsFile })[0]
        try {
            $stream=$archive.GetInputStream($entry)
            $buffer=[byte[]]::new(65536)
            while ($stream.Read($buffer,0,$buffer.Length) -gt 0) {}
        } catch { $rejected=$true }
    } finally {
        if ($stream) { $stream.Dispose() }
        $archive.Dispose(); $file.Dispose()
    }
    Check $rejected 'Encrypted ZIP unexpectedly opened with the wrong password'
}
function Extract-Private7z([string]$ArchivePath,[string]$OutputDirectory,[string]$Password) {
    New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
    $messages=& $sevenZip x $ArchivePath ("-o$OutputDirectory") ("-p$Password") -y -bd -bb0 2>&1
    if ($LASTEXITCODE -ne 0) { throw "Private 7z extraction failed: $messages" }
    $inner=Join-Path $OutputDirectory 'Protected contents.zip'
    Check (Test-Path -LiteralPath $inner -PathType Leaf) 'Private 7z did not contain the protected inner archive'
    return $inner
}
function Check-OuterWrongPasswordRejected([string]$ArchivePath,[string]$WrongPassword) {
    $previousPreference=$ErrorActionPreference
    try {
        # Windows PowerShell turns expected native stderr into ErrorRecords.
        # Inspect the exit code rather than stopping before the rejection assertion.
        $ErrorActionPreference='Continue'
        $messages=& $sevenZip l $ArchivePath ("-p$WrongPassword") -bd -bb0 2>&1
        $code=$LASTEXITCODE
    } finally { $ErrorActionPreference=$previousPreference }
    Check ($code -ne 0) 'Private 7z exposed its header with the wrong password'
    Check (-not (($messages | Out-String).Contains('Protected contents.zip'))) 'Wrong password revealed the outer archive entry'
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
    $password='correct horse battery staple'
    $output=Join-Path $testRoot ('all private export '+[char]0xe9+'.7z')
    Invoke-Private7z $image $output $password
    $firstExtract=Join-Path $testRoot 'first-extract'
    $inner=Extract-Private7z $output $firstExtract $password
    Check-EncryptedArchive $inner $expected $password
    Check-WrongPasswordRejected $inner 'wrong password value'
    # Replacing an existing destination also publishes a complete archive.
    Invoke-Private7z $image $output $password
    $secondExtract=Join-Path $testRoot 'second-extract'
    $inner=Extract-Private7z $output $secondExtract $password
    Check-EncryptedArchive $inner $expected $password
    Check ((Get-FileHash -LiteralPath $image -Algorithm SHA256).Hash -eq $sourceHash) 'Private 7z export modified its source filesystem'
    Check-OuterWrongPasswordRejected $output 'wrong password value'
    $rawBytes=[IO.File]::ReadAllBytes($output)
    $rawText=[Text.Encoding]::UTF8.GetString($rawBytes)
    Check (!$rawText.Contains('Compressed HPA export content.')) 'Private 7z exposes source plaintext bytes'
    Check (!$rawText.Contains('read me.txt')) 'Private 7z exposes an original filename without the password'
    Check (!$rawText.Contains('Protected contents.zip')) 'Private 7z exposes its encrypted header without the password'
    Check (!$rawText.Contains($password)) 'Private 7z contains the password in plaintext'
    Check ($rawBytes.Length -ge 6 -and $rawBytes[0] -eq 0x37 -and $rawBytes[1] -eq 0x7a -and
        $rawBytes[2] -eq 0xbc -and $rawBytes[3] -eq 0xaf -and $rawBytes[4] -eq 0x27 -and
        $rawBytes[5] -eq 0x1c) 'Output is not a standard 7z container'

    $emptyImage=Join-Path $testRoot 'empty.nth'
    $emptyZip=Join-Path $testRoot 'empty.7z'
    Invoke-Store create $emptyImage 1
    Invoke-Private7z $emptyImage $emptyZip $password
    $emptyInner=Extract-Private7z $emptyZip (Join-Path $testRoot 'empty-extract') $password
    Check-EncryptedArchive $emptyInner @{} $password
    Invoke-Private7z $image $image $password $true
    Check ((Get-FileHash -LiteralPath $image -Algorithm SHA256).Hash -eq $sourceHash) 'Private 7z output replaced the source image'

    $corrupt=Join-Path $testRoot 'corrupt.nth'
    Invoke-Store create $corrupt 1
    Invoke-Store mkdir $corrupt /docs
    Invoke-Store put $corrupt $small /docs/file.txt
    $file=[IO.File]::Open($corrupt,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
    try { $file.Position=2*512; $original=$file.ReadByte(); $file.Position=2*512; $file.WriteByte($original -bxor 90) }
    finally { $file.Dispose() }
    $corruptHash=(Get-FileHash -LiteralPath $corrupt -Algorithm SHA256).Hash
    $existing=Join-Path $testRoot 'keep.7z'
    [IO.File]::WriteAllText($existing,'Keep the existing destination')
    $existingHash=(Get-FileHash -LiteralPath $existing -Algorithm SHA256).Hash
    Invoke-Private7z $corrupt $existing $password $true
    Check ((Get-FileHash -LiteralPath $existing -Algorithm SHA256).Hash -eq $existingHash) 'Failed export damaged the existing destination'
    $missing=Join-Path $testRoot 'must-not-exist.7z'
    Invoke-Private7z $corrupt $missing $password $true
    Check (!(Test-Path -LiteralPath $missing)) 'Failed export published a partial 7z'
    Check ((Get-FileHash -LiteralPath $corrupt -Algorithm SHA256).Hash -eq $corruptHash) 'Failed export modified its source'
    Check (@(Get-ChildItem -LiteralPath $testRoot -Filter '*.partial').Count -eq 0) 'Private 7z export left a staging archive'
    Check (@(Get-ChildItem -LiteralPath $testRoot -Directory -Filter '*.staging').Count -eq 0) 'Private 7z export left a staging directory'
    Write-Host 'ALL PRIVATE 7Z EXPORT TESTS PASSED - encrypted headers, AES-256 layers, filename/content privacy, correct/wrong passwords, hierarchy, Unicode, integrity and atomic failure handling'
} finally { Remove-Item -LiteralPath $testRoot -Recurse -Force }
exit 0
