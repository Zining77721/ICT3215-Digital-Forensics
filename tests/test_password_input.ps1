# Exercise the actual workflow password-input boundary without invoking a disk
# operation: the child dot-sources the workflow, then reports only the mode.
$ErrorActionPreference = 'Stop'
$fixture = Join-Path $PSScriptRoot ('bin\password-input-' + [guid]::NewGuid() + '.ps1')
$workflow = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\disk_workflow.ps1'))
@'
param([string]$Workflow,[string]$Action)
$ErrorActionPreference = 'Stop'
. $Workflow -Action $Action -PasswordStdin
if ($script:LegacyNoPassword) { Write-Output 'MODE unencrypted' }
else { Write-Output 'MODE encrypted' }
'@ | Set-Content -LiteralPath $fixture -Encoding UTF8
try {
    foreach ($case in @(
        @{ Name='blank-create'; Action='Create'; Input="`n"; Exit=1; Expected='creation requires an encryption password' },
        @{ Name='password'; Action='Create'; Input="Sample vault password`n"; Exit=0; Expected='MODE encrypted' },
        @{ Name='short'; Action='Create'; Input="short`n"; Exit=1; Expected='12 to 128 characters' },
        @{ Name='missing'; Action='Create'; Input=''; Exit=1; Expected='Vault password input is missing' },
        @{ Name='legacy-open'; Action='Open'; Input="`n"; Exit=0; Expected='MODE unencrypted' },
        @{ Name='legacy-close'; Action='Close'; Input="`n"; Exit=0; Expected='MODE unencrypted' }
    )) {
        $start = [Diagnostics.ProcessStartInfo]::new()
        $start.FileName = 'powershell.exe'
        $start.Arguments = '-NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File "{0}" -Workflow "{1}" -Action {2}' -f $fixture,$workflow,$case.Action
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $start.RedirectStandardInput = $true
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        $child = [Diagnostics.Process]::new()
        $child.StartInfo = $start
        try {
            [void]$child.Start()
            $child.StandardInput.Write($case.Input)
            $child.StandardInput.Close()
            $output = $child.StandardOutput.ReadToEnd()
            $errors = $child.StandardError.ReadToEnd()
            $child.WaitForExit()
            if ($child.ExitCode -ne $case.Exit -or ($output + $errors) -notmatch [regex]::Escape($case.Expected)) {
                throw "Password input case failed: $($case.Name); exit=$($child.ExitCode); $output $errors"
            }
        } finally { $child.Dispose() }
    }
    Write-Host 'PASSWORD INPUT TESTS PASSED - required creation password, short/missing input and existing unencrypted access; no disk access'
} finally { Remove-Item -LiteralPath $fixture -ErrorAction SilentlyContinue }
