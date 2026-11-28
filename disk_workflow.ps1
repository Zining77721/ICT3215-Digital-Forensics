param(
    [ValidateSet('Plan', 'Prepare', 'Create', 'Open', 'Close', 'Online', 'DetectDestroy', 'Destroy', 'TripwireErase')][string]$Action = 'Plan',
    [ValidateRange(0,63)][int]$DiskNumber = 0,
    [ValidateRange(1,131071)][UInt64]$SizeMiB = 64,
    [string]$AtaSerial = '',
    [ValidatePattern('^[0-9A-F]{64}$')][string]$ResumeTarget,
    [switch]$Confirmed,
    [switch]$WaitForReconnect,
    [switch]$PasswordStdin,
    [ValidateRange(0,999)][int]$MaxUnlockAttempts = 0,
    [ValidateRange(0,10080)][int]$LockoutMinutes = 0,
    [ValidateRange(0,10080)][int]$AttemptWindowMinutes = 0,
    [ValidatePattern('^[0-9A-F]{64}$')][string]$TripwireTarget,
    [ValidatePattern('^[0-9A-F]{64}$')][string]$DestroyTarget
)

# Windows Storage handles NTFS relocation and partition resizing together.
# No formatting, GPT conversion, or raw partition-table rewriting is performed.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$script:VaultPassword = ''
$script:LegacyNoPassword = $false
if ($PasswordStdin) {
    $script:VaultPassword = [Console]::In.ReadLine()
    if ($null -eq $script:VaultPassword) { throw 'Vault password input is missing.' }
    if ($script:VaultPassword.Length -eq 0) {
        if ($Action -eq 'Create') { throw 'New vault creation requires an encryption password.' }
        $script:LegacyNoPassword = $true
    } elseif ($script:VaultPassword.Length -lt 12 -or $script:VaultPassword.Length -gt 128) {
        throw 'Use a vault password of 12 to 128 characters.'
    }
}

function Invoke-NthBackend {
    param([string[]]$Arguments, [string]$InputText = '', [switch]$Store)
    $exe = Join-Path $PSScriptRoot $(if ($Store) { 'bin\nothingthere-store.exe' } else { 'bin\nothingthere-ata.exe' })
    if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Required backend is missing: $exe" }
    $previousPreference = $ErrorActionPreference
    try {
        # Capture native stderr as diagnostic data, rather than printing the
        # same capacity failure on every reconnect poll. Exit code stays authoritative.
        $ErrorActionPreference = 'Continue'
        $previousSecret = [Environment]::GetEnvironmentVariable('NTH_VAULT_PASSWORD', 'Process')
        $effectiveArguments = $Arguments
        if ($Store -and $script:LegacyNoPassword) {
            $effectiveArguments = @('--legacy-no-password') + $Arguments
        } elseif ($Store) {
            if ([string]::IsNullOrEmpty($script:VaultPassword)) { throw 'Encrypted HPA access requires a password.' }
            [Environment]::SetEnvironmentVariable('NTH_VAULT_PASSWORD', $script:VaultPassword, 'Process')
        }
        try {
            $output = if ($InputText) { $InputText | & $exe @effectiveArguments 2>&1 } else { & $exe @effectiveArguments 2>&1 }
        } finally {
            if ($Store -and !$script:LegacyNoPassword) { [Environment]::SetEnvironmentVariable('NTH_VAULT_PASSWORD', $previousSecret, 'Process') }
        }
    } finally { $ErrorActionPreference = $previousPreference }
    $launchErrors = @($output | Where-Object {
        $_ -is [Management.Automation.ErrorRecord] -and
        $_.FullyQualifiedErrorId -notin @('NativeCommandError','NativeCommandErrorMessage')
    })
    if ($launchErrors.Count) { throw "Backend could not execute: $($launchErrors -join [Environment]::NewLine)" }
    if ($LASTEXITCODE -ne 0) {
        $failure = [InvalidOperationException]::new("Backend failed ($LASTEXITCODE): $($output -join [Environment]::NewLine)")
        $failure.Data['BackendExitCode'] = $LASTEXITCODE
        $failure.Data['PasswordRejected'] = $Store -and ($LASTEXITCODE -eq 2) -and
            (@($output | Where-Object { "$_" -ceq 'NTH_PASSWORD_REJECTED' }).Count -gt 0)
        $failure.Data['TripwirePending'] = $Store -and
            (@($output | Where-Object { "$_" -ceq 'NTH_TRIPWIRE_ERASE_PENDING' }).Count -gt 0)
        $failure.Data['VaultHeaderMissing'] = $Store -and ($LASTEXITCODE -eq 2) -and
            (@($output | Where-Object { "$_" -ceq 'No valid vault header found.' }).Count -gt 0)
        throw $failure
    }
    return $output
}

function Get-NthState {
    param([int]$Number, [string]$Serial)
    $lines = @(Invoke-NthBackend -Arguments @('--disk-state','--disk',"$Number",'--serial',$Serial))
    $state = @($lines | Where-Object { $_ -match '^NTH_STATE [0-9]+ [0-9]+$' })
    if ($state.Count -ne 1) { throw 'No unambiguous ATA state was returned.' }
    $parts = $state[0].Split(' ')
    $marker = @($lines | Where-Object { $_ -cmatch '^NTH_TRIPWIRE_REGION_MIB [0-9]+$' })
    if ($marker.Count -gt 1) { throw 'Ambiguous tripwire discovery anchor.' }
    $markerMiB = if ($marker.Count) { [UInt64]$marker[0].Split(' ')[1] } else { [UInt64]0 }
    if ($markerMiB -gt 131071) { throw 'Invalid tripwire discovery size.' }
    [pscustomobject]@{ Native = [UInt64]$parts[1] * 512; Current = [UInt64]$parts[2] * 512; TripwireMiB = $markerMiB }
}

function Get-GuardedDisk {
    param([int]$Number, [string]$Serial, [string]$ExpectedId = '')
    $ata = Get-NthState -Number $Number -Serial $Serial
    $disk = Get-Disk -Number $Number -ErrorAction Stop
    if ($disk.IsBoot -or $disk.IsSystem -or $disk.IsReadOnly -or
        "$($disk.BusType)" -ne 'USB' -or $disk.LogicalSectorSize -ne 512 -or
        "$($disk.PartitionStyle)" -notin @('MBR','RAW') -or [string]::IsNullOrWhiteSpace($disk.UniqueId)) {
        throw 'Requires a writable, non-system USB disk with 512-byte sectors and a RAW/MBR layout.'
    }
    if ($ExpectedId -and $disk.UniqueId -ne $ExpectedId) { throw 'Windows disk identity changed. Re-detect the device.' }
    [pscustomobject]@{ Disk = $disk; Ata = $ata }
}

function Get-DiskForSessionRecovery([int]$Number, [string]$Serial) {
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        try { return Get-GuardedDisk -Number $Number -Serial $Serial }
        catch {
            if ($attempt -eq 3) { throw }
            Start-Sleep -Milliseconds 750
        }
    }
}

function Get-HpaPolicyPath {
    param([string]$Serial)
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $key = ([BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Serial.Trim().ToUpperInvariant())))).Replace('-','') }
    finally { $sha.Dispose() }
    Join-Path $PSScriptRoot "hpa-state-$key.json"
}

function Get-SessionTarget {
    param([string]$Identity, [UInt64]$NativeBytes, [UInt64]$HiddenMiB)
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes("$NativeBytes/$HiddenMiB/$Identity")
        return [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-','')
    } finally { $sha.Dispose() }
}

function Get-OpenHintPath([string]$Serial) {
    (Get-HpaPolicyPath $Serial) -replace '\.json$', '-open.json'
}

function Read-OpenHint {
    param([string]$Serial, [string]$Identity, [UInt64]$NativeBytes)
    $path = Get-OpenHintPath $Serial
    if (!(Test-Path -LiteralPath $path)) { return $null }
    $record = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
    if ($record.Version -ne 1 -or $record.AtaSerial -cne $Serial.Trim().ToUpperInvariant() -or
        $record.Identity -cne $Identity -or [UInt64]$record.NativeBytes -ne $NativeBytes -or
        [UInt64]$record.HiddenMiB -lt 1 -or [UInt64]$record.HiddenMiB -gt 131071 -or
        [UInt64]$record.HiddenMiB * 1MB -ge $NativeBytes) {
        throw 'Saved Open recovery hint does not match this drive or has an invalid size.'
    }
    return $record
}

function Write-OpenHint {
    param([string]$Serial, [string]$Identity, [UInt64]$NativeBytes, [UInt64]$HiddenMiB)
    # Preserve a location candidate before volatile exposure, including when no
    # persistent-policy receipt exists. This is neither authentication nor proof
    # of a persistent SET MAX command, and is used only by Open verification.
    Write-AtomicJson (Get-OpenHintPath $Serial) ([ordered]@{ Version=1;
        AtaSerial=$Serial.Trim().ToUpperInvariant(); Identity=$Identity;
        NativeBytes=$NativeBytes; HiddenMiB=$HiddenMiB })
}

function Read-HpaPolicy {
    param([string]$Serial, [string]$Identity, [UInt64]$NativeBytes)
    $path = Get-HpaPolicyPath $Serial
    if (!(Test-Path -LiteralPath $path)) { return $null }
    $record = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
    if ($record.Version -ne 1 -or $record.AtaSerial -cne $Serial.Trim().ToUpperInvariant() -or
        $record.Identity -cne $Identity -or [UInt64]$record.NativeBytes -ne $NativeBytes -or
        $record.Exposed -isnot [bool] -or
        $record.Mode -notin @('Hidden','Native') -or [UInt64]$record.HiddenMiB -gt 131071 -or
        ($record.Mode -eq 'Hidden' -and ([UInt64]$record.HiddenMiB -lt 1 -or [UInt64]$record.HiddenMiB * 1MB -ge $NativeBytes))) {
        throw 'Saved HPA policy does not match this drive. Check the saved record before retrying.'
    }
    if ($record.PSObject.Properties.Name -contains 'ReclaimMiB') {
        if ([UInt64]$record.ReclaimMiB -gt 131071 -or
            ([UInt64]$record.ReclaimMiB -gt 0 -and ($record.Mode -ne 'Native' -or [UInt64]$record.ReclaimMiB*1MB -ge $NativeBytes))) {
            throw 'Invalid pending reclamation receipt; no erasure or extension is authorized by it.'
        }
    }
    return $record
}

function Write-HpaPolicy {
    param([string]$Serial, [string]$Identity, [UInt64]$NativeBytes, [UInt64]$HiddenMiB, [string]$Mode,
          [bool]$Exposed = $false, [UInt64]$ReclaimMiB = 0)
    # This receipt records an accepted/IDENTIFY-verified non-volatile command.
    # It is not proof of power-cycle survival and is never used as a raw-write address.
    $path = Get-HpaPolicyPath $Serial
    $record = [ordered]@{ Version=1; AtaSerial=$Serial.Trim().ToUpperInvariant(); Identity=$Identity;
        NativeBytes=$NativeBytes; HiddenMiB=$HiddenMiB; Mode=$Mode; Exposed=$Exposed; ReclaimMiB=$ReclaimMiB; Time=[DateTime]::UtcNow.ToString('o') }
    Write-AtomicJson $path $record
    if (!$Exposed) {
        $hintPath = Get-OpenHintPath $Serial
        if (Test-Path -LiteralPath $hintPath) { Remove-Item -LiteralPath $hintPath -ErrorAction Stop }
    }
}

function Write-AtomicJson($Path, $Record) {
    $temporary = $Path + '.' + [guid]::NewGuid().ToString('N') + '.tmp'
    try {
        $record | ConvertTo-Json | Set-Content -LiteralPath $temporary -Encoding UTF8
        # A virus scanner/indexer can briefly hold the previous receipt. Retry
        # only the atomic file operation; never resend a disk/SET MAX command.
        for ($attempt=0; $attempt -lt 10; $attempt++) {
            try {
                if (Test-Path -LiteralPath $path) { [IO.File]::Replace($temporary, $path, [NullString]::Value) }
                else { [IO.File]::Move($temporary, $path) }
                break
            } catch [IO.IOException] {
                if ($attempt -eq 9) { throw }
                Start-Sleep -Milliseconds 25
            }
        }
    } finally { if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary -Force } }
}

function Get-UnlockPolicyPath([string]$Serial) {
    (Get-HpaPolicyPath $Serial) -replace '\.json$', '-unlock.json'
}

function Read-UnlockPolicy($Path, $Target) {
    if (!(Test-Path -LiteralPath $Path)) { return $null }
    $record = Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
    if ($record.Version -notin @(1,2) -or $record.Target -cne $Target -or
        $record.MaxAttempts -notin (1..999) -or $record.Minutes -lt 1 -or $record.Minutes -gt 10080 -or
        $record.Failures -lt 0 -or $record.Failures -gt $record.MaxAttempts -or
        $record.Until -lt 0 -or ($record.Failures -eq $record.MaxAttempts) -ne ($record.Until -gt 0)) {
        throw 'Saved unlock policy is invalid or belongs to another vault.'
    }
    if ($record.Version -eq 2 -and
        ($record.WindowMinutes -notin (1..10080) -or $record.FailedAt -isnot [array] -or
         $record.FailedAt.Count -ne $record.Failures -or
         @($record.FailedAt | Where-Object { ($_ -isnot [int] -and $_ -isnot [long]) -or $_ -le 0 }).Count -ne 0)) {
        throw 'Saved unlock attempt window is invalid.'
    }
    return $record
}

function Get-UnlockTime {
    [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
}

function Read-TripwireErasure($Path, [string]$Identity, [UInt64]$NativeBytes) {
    if (!(Test-Path -LiteralPath $Path)) { return $null }
    $record = Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
    if ($record.Version -ne 1 -or [UInt64]$record.SizeMiB -lt 1 -or [UInt64]$record.SizeMiB -gt 131071 -or
        [UInt64]$record.SizeMiB * 1MB -ge $NativeBytes -or
        $record.Target -cne (Get-SessionTarget $Identity $NativeBytes ([UInt64]$record.SizeMiB)) -or
        $record.Stage -notin @('Erasing','Erased')) {
        throw 'Saved tripwire erasure belongs to a different vault or is invalid.'
    }
    return $record
}

function Assert-UnlockAvailable($Policy) {
    if ($Policy -and $Policy.Until -gt (Get-UnlockTime)) {
        $until = [DateTimeOffset]::FromUnixTimeSeconds($Policy.Until).ToLocalTime()
        Write-Host 'NTH_UNLOCK_LOCKED'
        $failure = [InvalidOperationException]::new("Vault unlock is locked until $($until.ToString('yyyy-MM-dd HH:mm:ss zzz')).")
        $failure.Data['UnlockLocked'] = $true
        throw $failure
    }
}

function Confirm-VaultAccess($Arguments, $Path, $Policy) {
    Assert-UnlockAvailable $Policy
    if ($Policy -and $Policy.Until -gt 0) {
        $Policy.Until = 0
        $Policy.Failures = 0
        if ($Policy.Version -eq 2) { $Policy.FailedAt = @() }
    }
    try { Invoke-NthBackend -Store -Arguments $Arguments | Write-Host }
    catch {
        if ($Policy -and $_.Exception.Data['PasswordRejected']) {
            $now = Get-UnlockTime
            if ($Policy.Version -eq 2) {
                $cutoff = $now - $Policy.WindowMinutes * 60
                $Policy.FailedAt = @($Policy.FailedAt | Where-Object { $_ -gt $cutoff }) + @($now)
                $Policy.Failures = $Policy.FailedAt.Count
            } else {
                $Policy.Failures++
            }
            if ($Policy.Failures -eq $Policy.MaxAttempts) {
                $Policy.Until = $now + $Policy.Minutes * 60
            }
            Write-AtomicJson $Path $Policy
            Assert-UnlockAvailable $Policy
            Write-Host "Password rejected. Attempts remaining: $($Policy.MaxAttempts - $Policy.Failures)."
        }
        throw
    }
    if ($Policy) {
        $Policy.Failures = 0
        if ($Policy.Version -eq 2) { $Policy.FailedAt = @() }
        Write-AtomicJson $Path $Policy
    }
}

function Get-DetectedVaultSize {
    param($Ata, $Policy, $OpenHint = $null)
    if ($Ata.Current -gt $Ata.Native) { throw 'Invalid ATA capacity; HPA size cannot be detected.' }
    $bytes = $Ata.Native - $Ata.Current
    if ($bytes -gt 0) {
        if ($bytes % 1MB -ne 0 -or $bytes / 1MB -gt 131071) {
            throw 'The active HPA is not a supported whole-MiB storage size.'
        }
        $size = [UInt64]($bytes / 1MB)
        if ($Policy -and $Policy.Mode -eq 'Hidden' -and [UInt64]$Policy.HiddenMiB -ne $size) {
            throw "HPA size mismatch: drive $size MiB, saved $($Policy.HiddenMiB) MiB. No disk changes were made."
        }
        return $size
    }
    # Native capacity may still be exposed after an interrupted editing session.
    # Read-HpaPolicy has already bound this record to serial, Windows identity
    # and native capacity. The filesystem must still verify before Open succeeds.
    if ($Ata.TripwireMiB -gt 0) {
        if ($Policy -and $Policy.Mode -eq 'Hidden' -and [UInt64]$Policy.HiddenMiB -ne $Ata.TripwireMiB) {
            throw 'The tripwire discovery anchor conflicts with the saved HPA size.'
        }
        # This is only a location hint. The storage backend blocks access and
        # authenticates the actual marker before any destructive recovery.
        return [UInt64]$Ata.TripwireMiB
    }
    if ($Policy -and $Policy.Mode -eq 'Hidden') { return [UInt64]$Policy.HiddenMiB }
    if ($OpenHint) { return [UInt64]$OpenHint.HiddenMiB }
    throw 'Cannot detect the HPA size. No active HPA or matching saved record. No disk changes were made.'
}

function Get-DetectedDestroySize {
    param($Ata, $Policy, $EraseReceipt)
    if ($Ata.Current -gt $Ata.Native) { throw 'Invalid ATA capacity; HPA size cannot be detected.' }
    $pending = $Policy -and ($Policy.PSObject.Properties.Name -contains 'ReclaimMiB') -and $Policy.ReclaimMiB -gt 0
    if ($pending) {
        if ($Ata.Current -ne $Ata.Native -or $EraseReceipt) {
            throw 'Pending reclamation conflicts with the current HPA or erasure state. No size was inferred.'
        }
        return [UInt64]$Policy.ReclaimMiB
    }
    if ($EraseReceipt) {
        $size = [UInt64]$EraseReceipt.SizeMiB
        if (($Policy -and $Policy.Mode -eq 'Hidden' -and [UInt64]$Policy.HiddenMiB -ne $size) -or
            ($Ata.Current -ne $Ata.Native -and $Ata.Native - $Ata.Current -ne $size * 1MB)) {
            throw 'Pending erasure conflicts with the current or saved HPA size. No size was inferred.'
        }
        return $size
    }
    if ($Ata.Current -lt $Ata.Native -or ($Policy -and $Policy.Mode -eq 'Hidden')) {
        # Do not use Open hints or unauthenticated tripwire discovery anchors as
        # the sole authority for erasure of an already exposed disk.
        $capacity = [pscustomobject]@{ Current=$Ata.Current; Native=$Ata.Native; TripwireMiB=0 }
        return Get-DetectedVaultSize $capacity $Policy
    }
    throw 'Cannot safely detect the HPA size for erasure. No active HPA or matching saved reservation. Reconnect drive power, or open and close the vault successfully, then retry. An Open recovery hint alone is not enough to authorize erasure.'
}

function Sync-DiskCapacity {
    param([int]$Number, [string]$Serial, [string]$Identity,
          [UInt64]$ExpectedBytes, [UInt64]$NativeBytes)
    # Driver refresh does not reset or power-cycle the device. It also independently
    # checks fresh SCSI capacity when available, not just ATA IDENTIFY.
    Invoke-NthBackend -Arguments @('--refresh-capacity','--disk',"$Number",'--serial',$Serial) | Write-Host
    for ($attempt = 0; $attempt -lt 3; $attempt++) {
        Update-Disk -Number $Number -ErrorAction Stop
        $check = Get-GuardedDisk $Number $Serial $Identity
        if ($check.Ata.Current -ne $ExpectedBytes -or $check.Ata.Native -ne $NativeBytes) {
            throw 'ATA capacity changed during Windows capacity verification.'
        }
        if ($check.Disk.Size -eq $ExpectedBytes) {
            Write-Host ('Windows capacity verified: {0:N2} GiB ({1} bytes).' -f ($ExpectedBytes / 1GB), $ExpectedBytes)
            return $check
        }
        if ($attempt -lt 2) { Start-Sleep -Milliseconds 200 }
    }
    $failure = [InvalidOperationException]::new("Windows capacity mismatch: expected $ExpectedBytes bytes; Windows reports $($check.Disk.Size). Concealment is not verified. Keep the disk offline.")
    $failure.Data['BackendExitCode'] = 107
    throw $failure
}

function Sync-PersistentCapacity {
    param([ref]$Number, [string]$Serial, [string]$Identity,
          [UInt64]$ExpectedBytes, [UInt64]$NativeBytes, [string]$Operation, [UInt64]$HiddenMiB)
    try { return Sync-DiskCapacity $Number.Value $Serial $Identity $ExpectedBytes $NativeBytes }
    catch {
        if ($_.Exception.Data['BackendExitCode'] -notin @(106,107)) { throw }
        Write-Host "Capacity refresh requires adapter re-enumeration: $($_.Exception.Message)"
    }

    # Only a matching receipt for an accepted persistent setting permits a port
    # cycle. Routine Open/Online, partial writes and rejected SET MAX never reach it.
    $policy = Read-HpaPolicy $Serial $Identity $NativeBytes
    $allowed = $policy -and !$policy.Exposed -and (
        ($Operation -in @('Close','TripwireErase') -and $policy.Mode -eq 'Hidden' -and
            [UInt64]$policy.HiddenMiB -eq $HiddenMiB -and $ExpectedBytes -eq $NativeBytes-$HiddenMiB*1MB) -or
        ($Operation -eq 'Destroy' -and $policy.Mode -eq 'Native' -and $ExpectedBytes -eq $NativeBytes))
    if (!$allowed) { throw 'Automatic USB refresh refused: no matching accepted persistent capacity setting.' }
    $check = Get-GuardedDisk $Number.Value $Serial $Identity
    if (!$check.Disk.IsOffline -or $check.Ata.Current -ne $ExpectedBytes -or $check.Ata.Native -ne $NativeBytes) {
        throw 'Automatic USB refresh refused: disk must remain offline with the expected ATA boundary.'
    }
    Save-WorkflowStage $Number.Value $Serial $Operation 'Cycling selected USB storage port to refresh capacity' $HiddenMiB
    Write-Host 'Refreshing the USB connection. The drive may return with a different disk number.'
    try {
        Invoke-NthBackend -Arguments @('--cycle-usb','--disk',"$($Number.Value)",'--serial',$Serial,'--expected-bytes',"$ExpectedBytes") `
            -InputText "CYCLE USB PHYSICALDRIVE$($Number.Value)" | Write-Host
    } catch {
        # A driver can report failure after a partial disconnect. Rediscover and
        # verify anyway; never assume the original disk number remains valid.
        Write-Host "Automatic USB cycle could not confirm success: $($_.Exception.Message)"
        if ($_.Exception.Data['BackendExitCode'] -in @(120,121,122,123,124,126)) {
            $failure = [InvalidOperationException]::new('Automatic USB refresh was unavailable or refused before the port was cycled. Manual reconnection is required for the capacity mismatch.')
            $failure.Data['BackendExitCode'] = 107
            throw $failure
        }
    }
    Start-Sleep -Milliseconds 500
    return Wait-VerifiedCapacity $Number $Serial $Identity $ExpectedBytes $NativeBytes 40 15 250
}

function Wait-VerifiedCapacity {
    param([ref]$Number, [string]$Serial, [string]$Identity, [UInt64]$ExpectedBytes,
          [UInt64]$NativeBytes, [int]$Attempts, [int]$TimeoutSeconds, [int]$PollMilliseconds)
    $announcedNumber = $null
    $reconnectTimer = [Diagnostics.Stopwatch]::StartNew()
    for ($attempt=0; $attempt -lt $Attempts -and $reconnectTimer.Elapsed.TotalSeconds -lt $TimeoutSeconds; $attempt++) {
        $matches = @()
        try { $matches = @(Get-Disk -ErrorAction Stop | Where-Object { $_.UniqueId -ceq $Identity -and "$($_.BusType)" -eq 'USB' }) }
        catch { Write-Host 'Waiting for Windows disk enumeration after the USB cycle.' }
        if ($matches.Count -gt 1) { throw 'Ambiguous Windows identity after USB cycle. No disk will be selected automatically.' }
        if ($matches.Count -eq 1) {
            $candidate = [int]$matches[0].Number
            $returned = $null
            try { $returned = Get-GuardedDisk $candidate $Serial $Identity }
            catch { Write-Host 'Waiting for the selected USB disk to become queryable again.' }
            if ($returned) {
                $Number.Value = $candidate # validated ATA serial AND Windows identity
                if ($announcedNumber -ne $candidate) { Write-Host "NTH_DISK_NUMBER $candidate"; $announcedNumber=$candidate }
                if (!$returned.Disk.IsOffline) {
                    Set-Disk -Number $candidate -IsOffline $true -ErrorAction Stop
                    $returned = Get-GuardedDisk $candidate $Serial $Identity
                }
                if ($returned.Ata.Current -ne $ExpectedBytes -or $returned.Ata.Native -ne $NativeBytes) {
                    throw 'Persistent ATA capacity did not return as expected after USB cycle. Disk left offline; no capacity command was retried.'
                }
                try {
                    $verified = Sync-DiskCapacity $candidate $Serial $Identity $ExpectedBytes $NativeBytes
                    Write-Host 'Reconnected drive verified: ATA, adapter and Windows capacity agree.'
                    return $verified
                } catch {
                    if ($_.Exception.Data['BackendExitCode'] -notin @(106,107)) { throw }
                }
            }
        }
        if ($attempt -lt $Attempts-1) { Start-Sleep -Milliseconds $PollMilliseconds }
    }
    $failure = [InvalidOperationException]::new('Automatic USB refresh did not verify the selected drive and capacity. Manual power disconnection/reconnection is still required.')
    $failure.Data['BackendExitCode'] = 107
    throw $failure
}

function Sync-WithReconnectWait {
    param([ref]$Number, [string]$Serial, [string]$Identity, [UInt64]$ExpectedBytes,
          [UInt64]$NativeBytes, [string]$Operation, [UInt64]$HiddenMiB, [bool]$Wait)
    try { return Sync-PersistentCapacity $Number $Serial $Identity $ExpectedBytes $NativeBytes $Operation $HiddenMiB }
    catch { if (!$Wait -or $_.Exception.Data['BackendExitCode'] -notin @(106,107)) { throw } }
    Save-WorkflowStage $Number.Value $Serial $Operation 'Waiting for physical reconnect; will resume automatically' $HiddenMiB
    Write-Host 'NTH_WAIT_RECONNECT'
    Write-Host 'Reconnect drive power within 60 seconds. Leave the app open; this operation will resume automatically. Do not start another erase.'
    $verified = Wait-VerifiedCapacity $Number $Serial $Identity $ExpectedBytes $NativeBytes 60 60 1000
    Write-Host 'Physical reconnect verified; resuming the current operation automatically.'
    return $verified
}

function Open-VerifiedNormalVolume {
    param([ref]$SelectedNumber, [string]$Serial, [string]$Identity,
          [UInt64]$ExpectedBytes, [UInt64]$NativeBytes, [string]$Operation, [UInt64]$HiddenMiB, [bool]$Wait)
    if ($Operation -in @('Close','TripwireErase')) { $null = Sync-WithReconnectWait $SelectedNumber $Serial $Identity $ExpectedBytes $NativeBytes $Operation $HiddenMiB $Wait }
    else { $null = Sync-DiskCapacity $SelectedNumber.Value $Serial $Identity $ExpectedBytes $NativeBytes }
    $Number = [int]$SelectedNumber.Value
    Set-Disk -Number $Number -IsOffline $false -ErrorAction Stop
    Update-Disk -Number $Number -ErrorAction Stop
    $online = Get-GuardedDisk $Number $Serial $Identity
    if ($online.Disk.IsOffline -or $online.Disk.Size -ne $ExpectedBytes -or
        $online.Ata.Current -ne $ExpectedBytes -or $online.Ata.Native -ne $NativeBytes) {
        throw 'Windows/ATA capacity or online state changed after bringing NTFS online. Concealment is not verified.'
    }
}

function Get-ResizeVolume {
    param([int]$Number)
    if ((Get-Disk -Number $Number -ErrorAction Stop).PartitionStyle -eq 'RAW') { return $null }
    $partitions = @(Get-Partition -DiskNumber $Number -ErrorAction Stop | Sort-Object Offset)
    if (!$partitions.Count) { return $null }
    # Initially support the project's single primary NTFS data partition.
    # Reject extended/logical, dynamic, multi-partition, boot and encrypted layouts.
    if ($partitions.Count -ne 1) { throw 'Automatic resizing currently requires one primary NTFS partition.' }
    $p = $partitions[0]
    $partitionLabel = "Disk $Number partition $($p.PartitionNumber)"
    if ($p.IsBoot -or $p.IsSystem) {
        throw "$partitionLabel is a boot or system partition. Automatic resizing requires a dedicated data partition."
    }
    if ($p.IsActive) {
        throw "$partitionLabel is marked active in the MBR. Automatic resizing requires an inactive primary NTFS data partition."
    }
    if ($p.MbrType -ne 7) {
        throw "$partitionLabel has MBR type $($p.MbrType). Automatic resizing requires a primary NTFS data partition with MBR type 7."
    }
    $v = $p | Get-Volume -ErrorAction Stop
    if (!$v -or $v.FileSystem -ne 'NTFS' -or "$($v.HealthStatus)" -ne 'Healthy') {
        throw 'The partition must contain a healthy, unlocked NTFS filesystem.'
    }
    # BitLocker is rejected even when unlocked; a missing query provider fails closed.
    $encrypted = @(Get-CimInstance -Namespace 'root/CIMV2/Security/MicrosoftVolumeEncryption' `
        -ClassName Win32_EncryptableVolume -ErrorAction Stop | Where-Object { $_.DeviceID -eq $v.Path })
    foreach ($entry in $encrypted) {
        $conversion = Invoke-CimMethod -InputObject $entry -MethodName GetConversionStatus -ErrorAction Stop
        if ($conversion.ReturnValue -ne 0 -or $conversion.ConversionStatus -ne 0) {
            throw 'Encrypted or partially encrypted NTFS volumes are not supported for automatic resizing.'
        }
    }
    return $p
}

function Get-ShrinkTarget {
    param([UInt64]$NativeBytes, [UInt64]$HiddenMiB, [UInt64]$Offset,
          [UInt64]$CurrentSize, [UInt64]$MinimumSize)
    $reserve = ($HiddenMiB + 1) * 1MB
    if ($reserve -ge $NativeBytes -or $Offset -ge ($NativeBytes - $reserve)) {
        throw 'The requested HPA storage region leaves no room for the NTFS partition and safety gap.'
    }
    # Round down to MiB alignment, preserving at least the full 1 MiB gap.
    [UInt64]$target = [Math]::Floor(($NativeBytes - $reserve - $Offset) / 1MB) * 1MB
    $target = [Math]::Min($target, $CurrentSize)
    if ($target -lt $MinimumSize -or $target -eq 0) {
        throw "Insufficient shrinkable space: NTFS minimum is $MinimumSize bytes; target is $target bytes."
    }
    return [UInt64]$target
}

function Save-WorkflowStage {
    param([int]$Number, [string]$Serial, [string]$Operation, [string]$Stage, [UInt64]$HiddenMiB)
    $record = [ordered]@{ Version = 1; DiskNumber = $Number; AtaSerial = $Serial;
        Operation = $Operation; Stage = $Stage; SizeMiB = $HiddenMiB; Time = [DateTime]::UtcNow.ToString('o') }
    $record | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $PSScriptRoot "operation-$Number.json") -Encoding UTF8
    Write-Host "[$Operation] $Stage"
}

function Invoke-VaultWorkflowCore {
    param([ValidateSet('Plan','Prepare','Create','Open','Close','Online','DetectDestroy','Destroy','TripwireErase')][string]$Operation,
          [int]$Number, [UInt64]$HiddenMiB, [string]$Serial, [bool]$Approved, [bool]$Wait = $false,
          [string]$ResumeKey, [int]$MaxAttempts, [int]$CooldownMinutes, [int]$WindowMinutes,
          [string]$BaitTarget, [string]$EraseTarget)
    if ([string]::IsNullOrWhiteSpace($Serial)) { throw 'Run Test ATA first; an exact ATA serial is required.' }
    if ($Number -lt 0 -or $Number -gt 63 -or
        ($Operation -notin @('Open','DetectDestroy') -and ($HiddenMiB -lt 1 -or $HiddenMiB -gt 131071))) {
        throw 'Invalid disk number or HPA size.'
    }
    if ($Operation -notin @('Plan','DetectDestroy') -and !$Approved) { throw 'This operation requires explicit confirmation.' }
    $initial = if ($Operation -eq 'Open' -and $ResumeKey) { Get-DiskForSessionRecovery $Number $Serial }
        else { Get-GuardedDisk -Number $Number -Serial $Serial }
    $identity = $initial.Disk.UniqueId
    $wasOffline = [bool]$initial.Disk.IsOffline
    if ($initial.Ata.TripwireMiB -gt 0 -and $Operation -in @('Plan','Prepare','Create')) {
        throw 'This disk is marked for tripwire erasure. Finish recovery before preparing storage.'
    }
    $changed = $false
    $wiped = $false
    $policy = Read-HpaPolicy $Serial $identity $initial.Ata.Native
    if ($Operation -in @('Plan','Prepare','Create') -and (Test-Path -LiteralPath (Get-OpenHintPath $Serial))) {
        throw 'An interrupted Open is recorded for this drive. Open the existing vault or finish recovery before preparing storage.'
    }
    $erasePath = (Get-HpaPolicyPath $Serial) -replace '\.json$', '-tripwire-erase.json'
    $eraseReceipt = Read-TripwireErasure $erasePath $identity $initial.Ata.Native
    if ($Operation -eq 'DetectDestroy' -or $EraseTarget) {
        $detected = Get-DetectedDestroySize $initial.Ata $policy $eraseReceipt
        if ($initial.Ata.TripwireMiB -gt 0 -and $initial.Ata.TripwireMiB -ne $detected) {
            throw 'The tripwire discovery anchor conflicts with the detected HPA size. No size was inferred.'
        }
        $target = Get-SessionTarget $identity $initial.Ata.Native $detected
        if ($Operation -eq 'DetectDestroy') {
            Write-Host "Detected HPA reservation: $detected MiB. No disk changes were made."
            Write-Host "NTH_DESTROY_SIZE_MIB $detected"
            Write-Host "NTH_DESTROY_TARGET $target"
            return
        }
        if ($HiddenMiB -ne $detected -or $EraseTarget -cne $target) {
            throw 'Destruction target changed after detection. Detect and confirm the HPA size again. No disk changes were made.'
        }
    }
    if ($eraseReceipt) {
        if ($Operation -notin @('TripwireErase','Destroy','Close')) {
            Write-Host 'NTH_TRIPWIRE_ERASE_PENDING'
            if ($Operation -eq 'Open') {
                Write-Host "NTH_VAULT_SIZE_MIB $($eraseReceipt.SizeMiB)"
                Write-Host "NTH_SESSION_TARGET $($eraseReceipt.Target)"
                if ($eraseReceipt.Stage -eq 'Erased') {
                    Write-Host 'NTH_TRIPWIRE_ERASED'
                    throw 'Vault erasure was verified. Use Close & hide vault to finish verifying drive capacity.'
                }
            }
            throw 'Tripwire erasure is pending. Retry Close with the original size, or use Erase & reclaim to finish recovery.'
        }
        if ([UInt64]$eraseReceipt.SizeMiB -ne $HiddenMiB) { throw 'HPA size does not match the pending tripwire erasure.' }
        if ($Operation -eq 'Close') {
            # A retry must never verify the destroyed filesystem or return to editing.
            $Operation = 'TripwireErase'
            $BaitTarget = $eraseReceipt.Target
        }
    }
    $pendingReclaim = $policy -and ($policy.PSObject.Properties.Name -contains 'ReclaimMiB') -and [UInt64]$policy.ReclaimMiB -gt 0
    if ($pendingReclaim -and ($Operation -notin @('Destroy','Online') -or
        ($Operation -eq 'Destroy' -and [UInt64]$policy.ReclaimMiB -ne $HiddenMiB))) {
        throw 'Reclamation is pending. Use Erase & reclaim with the original size to resume without another erase.'
    }
    if ($ResumeKey) {
        if ($Operation -ne 'Open' -or (Get-SessionTarget $identity $initial.Ata.Native $HiddenMiB) -cne $ResumeKey) {
            throw 'Session recovery refused: the original Windows identity, native capacity or storage size changed.'
        }
        if ($policy -and $policy.Mode -eq 'Hidden' -and !$policy.Exposed) {
            throw 'Session recovery refused: the saved session was explicitly closed.'
        }
        Write-Host '[Open] Restoring the verified editing session for the pending file operation.'
    } elseif ($Operation -eq 'Open') {
        $openHint = Read-OpenHint $Serial $identity $initial.Ata.Native
        $HiddenMiB = Get-DetectedVaultSize $initial.Ata $policy $openHint
    }
    $hiddenBytes = $HiddenMiB * 1MB
    $unlockPath = Get-UnlockPolicyPath $Serial
    $unlockTarget = Get-SessionTarget $identity $initial.Ata.Native $HiddenMiB
    $tripwirePath = (Get-HpaPolicyPath $Serial) -replace '\.json$', '-tripwire.json'
    $unlockPolicy = if ($Operation -in @('Open','Close')) { Read-UnlockPolicy $unlockPath $unlockTarget }
    if ($Operation -eq 'Open') {
        Assert-UnlockAvailable $unlockPolicy
    }
    if ($hiddenBytes -ge $initial.Ata.Native) { throw 'HPA storage must be smaller than the disk.' }
    if ($policy -and $policy.Mode -eq 'Hidden' -and [UInt64]$policy.HiddenMiB -ne $HiddenMiB) {
        if ($Operation -in @('Plan','Prepare','Create')) {
            $exposure = if ($policy.Exposed) { 'temporarily exposed and the disk may be offline' } else { 'concealed' }
            throw "An existing $($policy.HiddenMiB) MiB HPA is recorded for this drive ($exposure). Open it, or use Erase & reclaim before creating a replacement."
        }
        throw "HPA size does not match the saved HPA: requested $HiddenMiB MiB, saved $($policy.HiddenMiB) MiB."
    }
    try {
        if ($Operation -eq 'TripwireErase') {
            if ($BaitTarget -cne $unlockTarget -or (!$eraseReceipt -and
                (!$initial.Disk.IsOffline -or $initial.Ata.Current -ne $initial.Ata.Native))) {
                throw 'Tripwire erasure refused because the original exposed vault session could not be verified.'
            }
            if ((!$eraseReceipt -or $eraseReceipt.Stage -ne 'Erased') -and [string]::IsNullOrEmpty($script:VaultPassword)) {
                throw 'Erasing a tripwire-marked vault requires its password.'
            }
            $expected = $initial.Ata.Native - $hiddenBytes
            if ($initial.Ata.Current -notin @($initial.Ata.Native,$expected)) {
                throw 'Tripwire erasure refused: unexpected ATA capacity.'
            }
            if (!$eraseReceipt) {
                $eraseReceipt = [pscustomobject]@{ Version=1; Target=$unlockTarget; SizeMiB=$HiddenMiB; Stage='Erasing' }
                Write-AtomicJson $erasePath $eraseReceipt
            }
            Save-WorkflowStage $Number $Serial $Operation 'Erasing complete reserved region; disk must remain offline' $HiddenMiB
            $changed = $true
            Set-Disk -Number $Number -IsOffline $true -ErrorAction Stop
            $fresh = Get-GuardedDisk $Number $Serial $identity
            if (!$fresh.Disk.IsOffline -or $fresh.Ata.Native -ne $initial.Ata.Native -or
                $fresh.Ata.Current -ne $initial.Ata.Current) { throw 'Disk state changed before tripwire erasure.' }
            if ($fresh.Ata.Current -ne $fresh.Ata.Native) {
                Invoke-NthBackend -Arguments @('--restore-native','--disk',"$Number",'--serial',$Serial) `
                    -InputText "RESTORE NATIVE PHYSICALDRIVE$Number" | Write-Host
            }
            $fresh = Get-GuardedDisk $Number $Serial $identity
            if (!$fresh.Disk.IsOffline -or $fresh.Ata.Native -ne $initial.Ata.Native -or
                $fresh.Ata.Current -ne $initial.Ata.Native) { throw 'Native capacity did not verify before tripwire erasure.' }
            if ($eraseReceipt.Stage -eq 'Erased') {
                # Completed erasure is only read-verified on retry. Changed bytes are refused.
                Invoke-NthBackend -Arguments @('--verify-zero-hpa','--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial) | Write-Host
            } else {
                Invoke-NthBackend -Store -Arguments @('--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial,'erase-tripwire') | Write-Host
                $eraseReceipt.Stage = 'Erased'
                Write-AtomicJson $erasePath $eraseReceipt
            }
            $wiped = $true
            Write-Host 'NTH_TRIPWIRE_ERASED'
            $fresh = Get-GuardedDisk $Number $Serial $identity
            if (!$fresh.Disk.IsOffline -or $fresh.Ata.Native -ne $initial.Ata.Native -or
                $fresh.Ata.Current -ne $initial.Ata.Native) { throw 'Disk state changed before concealing the erased region.' }
            $command = if ($policy -and $policy.Mode -eq 'Hidden') { '--conceal-session' } else { '--create-hpa' }
            Invoke-NthBackend -Arguments @($command,'--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial) `
                -InputText "CREATE HPA PHYSICALDRIVE$Number" | Write-Host
            Write-HpaPolicy $Serial $identity $initial.Ata.Native $HiddenMiB 'Hidden'
            $policy = Read-HpaPolicy $Serial $identity $initial.Ata.Native
            Open-VerifiedNormalVolume ([ref]$Number) $Serial $identity $expected $initial.Ata.Native $Operation $HiddenMiB $Wait
            foreach ($receiptPath in @($tripwirePath,$unlockPath)) {
                if (Test-Path -LiteralPath $receiptPath) { Remove-Item -LiteralPath $receiptPath }
            }
            Save-WorkflowStage $Number $Serial $Operation 'Complete: vault contents erased and verified; HPA reservation retained and concealed' $HiddenMiB
            Remove-Item -LiteralPath $erasePath
            return
        }
        if ($Operation -in @('Close','Online')) {
            $existing = $initial.Ata.Native - $initial.Ata.Current
            if ($Operation -eq 'Online' -and $policy -and $policy.Mode -eq 'Hidden' -and $existing -eq 0) {
                throw 'The persistent HPA storage is temporarily exposed. Use Close & hide vault before bringing NTFS online.'
            }
            if ($existing -ne 0 -and $existing -ne $hiddenBytes) {
                throw "HPA size does not match the active HPA: requested $HiddenMiB MiB, active $(($initial.Ata.Native-$initial.Ata.Current)/1MB) MiB."
            }
            Save-WorkflowStage $Number $Serial $Operation 'Taking disk offline for capacity verification' $HiddenMiB
            $null = Get-GuardedDisk $Number $Serial $identity
            Set-Disk -Number $Number -IsOffline $true -ErrorAction Stop
            $changed = $true
            $expected = $initial.Ata.Current
            if ($Operation -eq 'Close') {
                $expected = $initial.Ata.Native - $hiddenBytes
                $persistentKnown = $policy -and $policy.Mode -eq 'Hidden' -and ($policy.Exposed -or $existing -eq $hiddenBytes)
                if ($policy -and $policy.Mode -eq 'Hidden' -and !$persistentKnown) {
                    Write-Host 'The recorded closed boundary is missing. Persistence has not survived or was changed externally; a persistent command is required again.'
                }
                if (!$persistentKnown -or $existing -eq 0) {
                    Assert-UnlockAvailable $unlockPolicy
                    # Existing v0.4 boundaries may be volatile. Expose and verify
                    # before explicitly migrating them to the persistent form.
                    if ($existing -ne 0) {
                        Invoke-NthBackend -Arguments @('--restore-native','--disk',"$Number",'--serial',$Serial) `
                            -InputText "RESTORE NATIVE PHYSICALDRIVE$Number" | Write-Host
                    }
                    Save-WorkflowStage $Number $Serial $Operation 'Verifying stored files before concealment' $HiddenMiB
                    # Close must also be able to verify and safely conceal a
                    # pre-v0.7 legacy vault. The backend emits an explicit
                    # unencrypted warning and permits no mutation in this mode.
                    try {
                        Confirm-VaultAccess @('--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial,'verify-for-close') $unlockPath $unlockPolicy
                    } catch {
                        # Older versions could leave an erased reservation exposed after
                        # Open failed. Re-hide it only after a read-only full zero check.
                        if (!$persistentKnown -or !$policy.Exposed -or !$_.Exception.Data['VaultHeaderMissing']) { throw }
                        Invoke-NthBackend -Arguments @('--verify-zero-hpa','--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial) | Write-Host
                        Write-Host 'Erased reservation verified; restoring concealment.'
                    }
                    $check = Get-GuardedDisk $Number $Serial $identity
                    if ($check.Ata.Current -ne $initial.Ata.Native) { throw 'ATA capacity changed before concealment.' }
                    $command = if ($persistentKnown) { '--conceal-session' } else { '--create-hpa' }
                    Invoke-NthBackend -Arguments @($command,'--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial) `
                        -InputText "CREATE HPA PHYSICALDRIVE$Number" | Write-Host
                    if (!$persistentKnown) {
                        Write-HpaPolicy $Serial $identity $initial.Ata.Native $HiddenMiB 'Hidden'
                        $policy = Read-HpaPolicy $Serial $identity $initial.Ata.Native
                    Write-Host 'Hidden boundary saved. Power-loss concealment still requires a hardware check.'
                    }
                } else { Write-Host 'The saved persistent boundary is already active; verifying Windows capacity without another non-volatile command.' }
                Write-HpaPolicy $Serial $identity $initial.Ata.Native $HiddenMiB 'Hidden'
                $policy = Read-HpaPolicy $Serial $identity $initial.Ata.Native
                Write-Host 'NTH_PERSISTENT_CONFIGURED'
            }
            Save-WorkflowStage $Number $Serial $Operation 'Refreshing and verifying Windows visible capacity' $HiddenMiB
            Open-VerifiedNormalVolume ([ref]$Number) $Serial $identity $expected $initial.Ata.Native $Operation $HiddenMiB $Wait
            Save-WorkflowStage $Number $Serial $Operation 'Complete: ATA and Windows capacity verified; normal volume online' $HiddenMiB
            return
        }
        if ($Operation -in @('Open','Destroy')) {
            $existing = $initial.Ata.Native - $initial.Ata.Current
            if ($existing -ne 0 -and $existing -ne $hiddenBytes) {
                throw "HPA size does not match the active HPA: requested $HiddenMiB MiB, active $(($initial.Ata.Native-$initial.Ata.Current)/1MB) MiB."
            }
            Save-WorkflowStage $Number $Serial $Operation 'Taking disk offline' $HiddenMiB
            $beforeOffline = Get-GuardedDisk $Number $Serial $identity
            if ($beforeOffline.Ata.Native -ne $initial.Ata.Native -or
                $beforeOffline.Ata.Current -ne $initial.Ata.Current) {
                throw 'ATA capacity changed after HPA size detection. Operation refused.'
            }
            Set-Disk -Number $Number -IsOffline $true -ErrorAction Stop
            $changed = $true
            if ($pendingReclaim -and $initial.Ata.Current -ne $initial.Ata.Native) {
                throw 'Pending native-capacity reclamation has an unexpected HPA boundary. Disk offline; review before proceeding.'
            }
            $beforeExposure = Get-GuardedDisk $Number $Serial $identity
            if (!$beforeExposure.Disk.IsOffline) {
                throw 'Disk did not stay offline. Operation refused before restoring native capacity.'
            }
            if ($beforeExposure.Ata.Native -ne $initial.Ata.Native -or
                $beforeExposure.Ata.Current -ne $initial.Ata.Current) {
                throw 'ATA capacity changed after HPA size detection. Disk left offline.'
            }
            if ($Operation -eq 'Open') {
                Write-OpenHint $Serial $identity $initial.Ata.Native $HiddenMiB
            }
            Invoke-NthBackend -Arguments @('--restore-native','--disk',"$Number",'--serial',$Serial) `
                -InputText "RESTORE NATIVE PHYSICALDRIVE$Number" | Write-Host
            $check = Get-GuardedDisk $Number $Serial $identity
            if ($check.Ata.Current -ne $check.Ata.Native -or $check.Ata.Native -ne $initial.Ata.Native) {
                throw 'Native capacity was not restored or ATA capacity changed.'
            }
            if ($Operation -eq 'Open') {
                if ($policy -and $policy.Mode -eq 'Hidden') {
                    Write-HpaPolicy $Serial $identity $initial.Ata.Native $HiddenMiB 'Hidden' $true
                }
                # Windows/SCSI may retain the smaller power-on capacity. All file
                # I/O uses bounded SAT commands and NTFS remains offline.
                try {
                    Confirm-VaultAccess @('--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial,'verify') $unlockPath $unlockPolicy
                } catch {
                    $openFailure = $_
                    if ($_.Exception.Data['TripwirePending']) {
                        # A clean installation learns the pending state from the disk,
                        # never from a normal filesystem snapshot or a local timer.
                        Write-AtomicJson $erasePath ([ordered]@{ Version=1; Target=$unlockTarget; SizeMiB=$HiddenMiB; Stage='Erasing' })
                        Write-Host 'NTH_TRIPWIRE_ERASE_PENDING'
                        Write-Host "NTH_VAULT_SIZE_MIB $HiddenMiB"
                        Write-Host "NTH_SESSION_TARGET $unlockTarget"
                    }
                    if ($unlockPolicy -and $existing -eq $hiddenBytes -and $policy -and $policy.Mode -eq 'Hidden' -and
                        ($_.Exception.Data['PasswordRejected'] -or $_.Exception.Data['UnlockLocked'])) {
                        try {
                            $fresh = Get-GuardedDisk $Number $Serial $identity
                            if (!$fresh.Disk.IsOffline -or $fresh.Ata.Native -ne $initial.Ata.Native -or
                                $fresh.Ata.Current -ne $fresh.Ata.Native) { throw 'Disk state changed before re-concealment.' }
                            Invoke-NthBackend -Arguments @('--conceal-session','--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial) `
                                -InputText "CREATE HPA PHYSICALDRIVE$Number" | Write-Host
                            $fresh = Get-GuardedDisk $Number $Serial $identity
                            if ($fresh.Ata.Current -ne $initial.Ata.Current) { throw 'The original HPA boundary could not be verified.' }
                            Write-HpaPolicy $Serial $identity $initial.Ata.Native $HiddenMiB 'Hidden'
                        } catch {
                            Write-Host "Could not verify re-concealment after the failed unlock. The disk remains offline. $($_.Exception.Message)"
                        }
                    }
                    if ($openFailure.Exception.Data['VaultHeaderMissing'] -and $policy -and $policy.Mode -eq 'Hidden' -and
                        ($existing -eq $hiddenBytes -or $policy.Exposed)) {
                        try {
                            $fresh = Get-GuardedDisk $Number $Serial $identity
                            if (!$fresh.Disk.IsOffline -or $fresh.Ata.Native -ne $initial.Ata.Native -or
                                $fresh.Ata.Current -ne $fresh.Ata.Native) { throw 'Disk state changed before re-concealment.' }
                            Invoke-NthBackend -Arguments @('--conceal-session','--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial) `
                                -InputText "CREATE HPA PHYSICALDRIVE$Number" | Write-Host
                            $fresh = Get-GuardedDisk $Number $Serial $identity
                            if ($fresh.Ata.Current -ne $initial.Ata.Native - $hiddenBytes) { throw 'The saved HPA boundary could not be verified.' }
                            Write-HpaPolicy $Serial $identity $initial.Ata.Native $HiddenMiB 'Hidden'
                            if (!$wasOffline) {
                                Open-VerifiedNormalVolume ([ref]$Number) $Serial $identity ($initial.Ata.Native-$hiddenBytes) $initial.Ata.Native 'Open' $HiddenMiB $false
                            }
                            $changed = $false
                            Write-Host 'NTH_OPEN_RESTORED'
                            if (!$wasOffline) { Write-Host 'NTH_OPEN_RESTORED_ONLINE' }
                            Write-Host 'No vault was opened. The saved HPA boundary has been restored.'
                        } catch {
                            Write-Host 'NTH_OPEN_RECOVERY_REQUIRED'
                            Write-Host "NTH_VAULT_SIZE_MIB $HiddenMiB"
                            Write-Host "Recovery incomplete. Retry Close & hide vault. $($_.Exception.Message)"
                        }
                    }
                    throw $openFailure
                }
                $verified = Get-GuardedDisk $Number $Serial $identity
                if (!$verified.Disk.IsOffline -or $verified.Ata.Native -ne $initial.Ata.Native -or $verified.Ata.Current -ne $initial.Ata.Native) {
                    throw 'ATA capacity changed during stored-file verification. Disk left offline.'
                }
                Save-WorkflowStage $Number $Serial $Operation 'HPA files open via ATA; temporary exposure, disk offline' $HiddenMiB
                Write-Host "NTH_VAULT_SIZE_MIB $HiddenMiB"
                Write-Host "NTH_SESSION_TARGET $(Get-SessionTarget $identity $verified.Ata.Native $HiddenMiB)"
                return
            }
            if ($pendingReclaim) {
            Write-Host 'Resuming reclamation. The vault will not be erased again.'
            } else {
                Save-WorkflowStage $Number $Serial $Operation 'Zeroing and verifying HPA storage' $HiddenMiB
                Invoke-NthBackend -Arguments @('--destroy-hpa','--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial) `
                    -InputText "DESTROY HPA PHYSICALDRIVE$Number" | Write-Host
            }
            $wiped = $true
            Write-Host 'NTH_VAULT_DESTROYED'
            Save-WorkflowStage $Number $Serial $Operation 'HPA storage erased; permanently removing HPA before extension' $HiddenMiB
            if (!$policy -or $policy.Mode -ne 'Native' -or $initial.Ata.Current -ne $initial.Ata.Native) {
                Invoke-NthBackend -Arguments @('--remove-hpa','--disk',"$Number",'--serial',$Serial) `
                    -InputText "REMOVE HPA PHYSICALDRIVE$Number" | Write-Host
            }
            Write-HpaPolicy $Serial $identity $initial.Ata.Native 0 'Native' $false $HiddenMiB
            $policy = Read-HpaPolicy $Serial $identity $initial.Ata.Native
            Write-Host 'NTH_RECLAIM_PENDING'
            $null = Sync-WithReconnectWait ([ref]$Number) $Serial $identity $initial.Ata.Native $initial.Ata.Native $Operation $HiddenMiB $Wait
            Save-WorkflowStage $Number $Serial $Operation 'Read-only zero verification before extending NTFS' $HiddenMiB
            Invoke-NthBackend -Arguments @('--verify-zero-hpa','--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial) | Write-Host
            $check = Get-GuardedDisk $Number $Serial $identity
            if ($check.Ata.Current -ne $check.Ata.Native) { throw 'HPA unexpectedly enabled; extension refused.' }
            Set-Disk -Number $Number -IsOffline $false -ErrorAction Stop
            Update-Disk -Number $Number -ErrorAction Stop
            if ((Get-Disk -Number $Number).Size -ne $check.Ata.Native) {
                throw 'Windows has not refreshed native capacity. Extension stopped; rescan before retrying.'
            }
            $p = Get-ResizeVolume $Number
            if ($p) {
                $limits = Get-PartitionSupportedSize -DiskNumber $Number -PartitionNumber $p.PartitionNumber -ErrorAction Stop
                if ($limits.SizeMax -lt $p.Size -or ($p.Offset + $limits.SizeMax) -gt $check.Ata.Native) {
                    throw 'Invalid extension boundary returned by Windows.'
                }
                if ($limits.SizeMax -gt $p.Size) {
                    $check = Get-GuardedDisk $Number $Serial $identity
                    if ($check.Ata.Current -ne $check.Ata.Native) { throw 'HPA state changed before extension.' }
                    $fresh = Get-ResizeVolume $Number
                    if (!$fresh -or $fresh.Offset -ne $p.Offset -or $fresh.Size -ne $p.Size -or
                        $fresh.PartitionNumber -ne $p.PartitionNumber) { throw 'Partition layout changed before extension.' }
                    Resize-Partition -DiskNumber $Number -PartitionNumber $p.PartitionNumber -Size $limits.SizeMax -ErrorAction Stop
                    $after = Get-ResizeVolume $Number
                    if ($after.Offset -ne $p.Offset -or $after.Size -ne $limits.SizeMax) { throw 'Extension verification failed.' }
                }
            } else { Write-Host 'No NTFS partition exists to extend; native capacity is available.' }
            Write-HpaPolicy $Serial $identity $initial.Ata.Native 0 'Native'
            if (Test-Path -LiteralPath $unlockPath) { Remove-Item -LiteralPath $unlockPath }
            if (Test-Path -LiteralPath $tripwirePath) { Remove-Item -LiteralPath $tripwirePath }
            if (Test-Path -LiteralPath $erasePath) { Remove-Item -LiteralPath $erasePath }
            Save-WorkflowStage $Number $Serial $Operation 'Complete: vault erased and full drive capacity restored' $HiddenMiB
            return
        }

        if ($initial.Ata.Current -ne $initial.Ata.Native -or ($policy -and $policy.Mode -eq 'Hidden')) {
            throw 'This drive already has reserved HPA storage. Open it, or erase and reclaim it before creating a new vault.'
        }
        if ($Operation -eq 'Plan' -and $initial.Disk.IsOffline) {
            throw 'Shrinkability assessment requires NTFS online. Native capacity is exposed; bring the disk online to plan.'
        }
        if ($Operation -ne 'Plan') {
            Save-WorkflowStage $Number $Serial $Operation 'Checking NTFS shrinkability' $HiddenMiB
            $null = Get-GuardedDisk $Number $Serial $identity
            Set-Disk -Number $Number -IsOffline $false -ErrorAction Stop
            $changed = $true
            Update-Disk -Number $Number -ErrorAction Stop
        }
        $p = Get-ResizeVolume $Number
        if ((Get-Disk -Number $Number).Size -ne $initial.Ata.Native) {
            throw 'Windows capacity does not match native ATA capacity. Rescan before preparing the disk.'
        }
        if ($p) {
            $limits = Get-PartitionSupportedSize -DiskNumber $Number -PartitionNumber $p.PartitionNumber -ErrorAction Stop
            if ($limits.SizeMin -le 0 -or $limits.SizeMin -gt $p.Size -or $limits.SizeMax -lt $p.Size) {
                throw 'Windows returned inconsistent NTFS supported sizes.'
            }
            $target = Get-ShrinkTarget $initial.Ata.Native $HiddenMiB $p.Offset $p.Size $limits.SizeMin
            Write-Host "NTFS partition $($p.PartitionNumber): current $($p.Size), supported minimum $($limits.SizeMin), planned $target bytes."
            if ($Operation -ne 'Plan' -and $target -lt $p.Size) {
                Save-WorkflowStage $Number $Serial $Operation 'Shrinking NTFS and partition' $HiddenMiB
                $check = Get-GuardedDisk $Number $Serial $identity
                if ($check.Ata.Current -ne $check.Ata.Native) { throw 'Capacity changed before resizing.' }
                $fresh = Get-ResizeVolume $Number
                if ($fresh.Offset -ne $p.Offset -or $fresh.Size -ne $p.Size -or $fresh.PartitionNumber -ne $p.PartitionNumber) {
                    throw 'Partition layout changed since planning.'
                }
                Resize-Partition -DiskNumber $Number -PartitionNumber $p.PartitionNumber -Size $target -ErrorAction Stop
                $after = Get-ResizeVolume $Number
                if ($after.Offset -ne $p.Offset -or $after.Size -ne $target) { throw 'Shrink verification failed.' }
            }
        }
        if ($Operation -eq 'Plan') { Write-Host 'PLAN VERDICT: READY - requested space exists or NTFS can shrink sufficiently. No disk changes made.'; return }
        $null = Get-GuardedDisk $Number $Serial $identity
        Set-Disk -Number $Number -IsOffline $true -ErrorAction Stop
        Invoke-NthBackend -Arguments @('--plan-hpa','--disk',"$Number",'--size-mib',"$HiddenMiB") | Write-Host
        $null = Get-GuardedDisk $Number $Serial $identity
        if ($Operation -eq 'Create') {
            Save-WorkflowStage $Number $Serial $Operation 'Initialising filesystem directly in reserved sectors' $HiddenMiB
            Invoke-NthBackend -Store -Arguments @('--disk',"$Number",'--size-mib',"$HiddenMiB",'--serial',$Serial,'create') | Write-Host
            if ($MaxAttempts -gt 0) {
                $receipt = [ordered]@{ Version=1; Target=$unlockTarget;
                    MaxAttempts=$MaxAttempts; Minutes=$CooldownMinutes; Failures=0; Until=0 }
                if ($WindowMinutes -gt 0) {
                    $receipt.Version = 2
                    $receipt['WindowMinutes'] = $WindowMinutes
                    $receipt['FailedAt'] = @()
                }
                Write-AtomicJson $unlockPath $receipt
            } elseif (Test-Path -LiteralPath $unlockPath) { Remove-Item -LiteralPath $unlockPath }
            if (Test-Path -LiteralPath $tripwirePath) { Remove-Item -LiteralPath $tripwirePath }
        }
        Save-WorkflowStage $Number $Serial $Operation 'Prepared; disk offline and native range exposed' $HiddenMiB
        if ($Operation -eq 'Create') { Write-Host "NTH_SESSION_TARGET $(Get-SessionTarget $identity $initial.Ata.Native $HiddenMiB)" }
    } catch {
        $capacityMismatch = $_.Exception.Data['BackendExitCode'] -in @(106,107)
        if ($changed) {
            # Never blindly bring an incompletely written or exposed drive online.
            try { $null = Get-GuardedDisk $Number $Serial $identity; Set-Disk -Number $Number -IsOffline $true -ErrorAction Stop } catch {}
            if ($capacityMismatch -and $policy -and
                (($Operation -in @('Close','TripwireErase') -and $policy.Mode -eq 'Hidden') -or
                 ($Operation -eq 'Destroy' -and $policy.Mode -eq 'Native'))) {
                Save-WorkflowStage $Number $Serial $Operation 'Reconnect required; persistent command accepted, Windows capacity not verified' $HiddenMiB
                Write-Host 'NTH_RECONNECT_REQUIRED'
                Write-Host 'The persistent setting was accepted, but the adapter reports the old capacity. With the disk offline, disconnect drive power, reconnect, re-detect its number, then retry this same operation. Do not recreate HPA storage or extend NTFS manually.'
            }
            if ($Operation -eq 'TripwireErase') {
                Write-Host 'Tripwire recovery is pending. The receipt is retained. Retry Close & hide vault. After restarting the app, select the same drive and use Open vault to load the pending recovery before retrying Close. Do not recreate storage.'
            }
            elseif ($wiped) { Write-Host 'HPA storage erasure succeeded. Permanent HPA removal and Windows native capacity must both verify before NTFS can extend. If a persistent command was rejected, power-cycle and retry Erase & reclaim.' }
            else { Write-Host 'Operation stopped. Drive left offline where its identity could be verified. Any completed shrinking has not been undone.' }
        }
        throw
    }
}

function Invoke-VaultWorkflow {
    param([string]$Operation, [int]$Number, [UInt64]$HiddenMiB, [string]$Serial,
          [bool]$Approved, [bool]$Wait = $false, [string]$ResumeKey = '',
          [ValidateRange(0,999)][int]$MaxAttempts = 0, [ValidateRange(0,10080)][int]$CooldownMinutes = 0,
          [ValidateRange(0,10080)][int]$WindowMinutes = 0,
          [string]$BaitTarget = '', [string]$EraseTarget = '')
    if ($Operation -eq 'Create' -and ($script:LegacyNoPassword -or [string]::IsNullOrEmpty($script:VaultPassword))) {
        throw 'New vault creation requires an encryption password.'
    }
    if ($EraseTarget -and ($Operation -ne 'Destroy' -or $EraseTarget -cnotmatch '^[0-9A-F]{64}$')) {
        throw 'A detected destruction target is valid only for Destroy.'
    }
    if (($Operation -eq 'TripwireErase' -and $BaitTarget -cnotmatch '^[0-9A-F]{64}$') -or
        ($BaitTarget -and $Operation -ne 'TripwireErase')) {
        throw 'Tripwire erasure requires the matching verified session target.'
    }
    if (($MaxAttempts -gt 0) -ne ($CooldownMinutes -gt 0) -or
        ($WindowMinutes -gt 0 -and $MaxAttempts -eq 0) -or
        ($MaxAttempts -gt 0 -and $Operation -ne 'Create')) {
        throw 'Set both the maximum attempts and lockout minutes when creating a vault.'
    }
    $key = [IO.Path]::GetFileNameWithoutExtension((Get-HpaPolicyPath $Serial))
    $mutex = [Threading.Mutex]::new($false, "Global\NothingThere-$key")
    $held = $false
    try {
        try { $held = $mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $held = $true }
        if (!$held) { throw 'Another NothingThere disk workflow is running for this drive.' }
        Invoke-VaultWorkflowCore $Operation $Number $HiddenMiB $Serial $Approved $Wait $ResumeKey $MaxAttempts $CooldownMinutes $WindowMinutes $BaitTarget $EraseTarget
    } finally {
        if ($held) { $mutex.ReleaseMutex() }
        $mutex.Dispose()
    }
}

if ($MyInvocation.InvocationName -ne '.') {
    try { Invoke-VaultWorkflow $Action $DiskNumber $SizeMiB $AtaSerial ([bool]$Confirmed) ([bool]$WaitForReconnect) $ResumeTarget $MaxUnlockAttempts $LockoutMinutes $AttemptWindowMinutes $TripwireTarget $DestroyTarget }
    catch {
        [Console]::Error.WriteLine("[$Action] $($_.Exception.Message)")
        exit 1
    }
    finally { $script:VaultPassword = '' }
}
