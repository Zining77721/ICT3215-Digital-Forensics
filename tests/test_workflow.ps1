# All Windows disk commands and native executables are replaced below.
# These tests never enumerate or change physical disks.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\disk_workflow.ps1')
$script:policyFile = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ('bin\nth-policy-' + [guid]::NewGuid() + '.json')))
New-Item -ItemType Directory -Path (Split-Path -Parent $script:policyFile) -Force | Out-Null
function Get-HpaPolicyPath { param([string]$Serial) return $script:policyFile }
function Get-UnlockTime {
    if ($script:fixtureUnlockTime) { return $script:fixtureUnlockTime }
    [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
}

function Reset-Fixture {
    $script:fixtureUnlockTime = 0
    $script:events = [System.Collections.Generic.List[string]]::new()
    $script:native = [UInt64](60GB)
    $script:current = $script:native
    $script:persistentBoundary = $script:native
    $script:persistentWrites = 0
    if (Test-Path -LiteralPath $script:policyFile) { Remove-Item -LiteralPath $script:policyFile -Force }
    $unlockFile = Get-UnlockPolicyPath 'ATA-FIXTURE'
    if (Test-Path -LiteralPath $unlockFile) { Remove-Item -LiteralPath $unlockFile -Force }
    $tripwireFile = $script:policyFile -replace '\.json$', '-tripwire.json'
    if (Test-Path -LiteralPath $tripwireFile) { Remove-Item -LiteralPath $tripwireFile -Force }
    $script:disk = [pscustomobject]@{ Number=1; IsBoot=$false; IsSystem=$false; IsReadOnly=$false;
        IsOffline=$false; BusType='USB'; LogicalSectorSize=512; PartitionStyle='MBR'; UniqueId='fixture'; Size=$script:native }
    $script:part = [pscustomobject]@{ PartitionNumber=1; IsBoot=$false; IsSystem=$false; IsActive=$false;
        MbrType=7; Offset=[UInt64](1MB); Size=[UInt64]($script:native-1MB) }
    $script:minimum = [UInt64](1GB)
    $script:failAt = ''
    $script:encrypted = $false
    $script:diskCalls = 0
    $script:changeIdentityAt = 9999
    $script:cycleSupported = $false
    $script:afterCycleNumber = 1
    $script:cycleCount = 0
    $script:cycleWrongBoundary = $false
    $script:cycleWrongIdentity = $false
    $script:cycleWrongSerial = $false
    $script:cycleMissing = $false
    $script:cycleDuplicate = $false
    $script:cycleAcceptedNoRefresh = $false
    $script:manualReconnectAfter = 0
    $script:manualTicks = 0
    $script:manualDiskNumber = 6
    $script:zeroChanged = $false
    $script:stateCalls = 0
    $script:changeCapacityAt = 9999
}

function Invoke-NthBackend {
    param([string[]]$Arguments, [string]$InputText='', [switch]$Store)
    $script:events.Add('backend:' + ($Arguments -join ' '))
    if ($Arguments -contains '--disk-state') {
        $script:stateCalls++
        if ($script:stateCalls -eq $script:changeCapacityAt) { $script:current -= 1MB }
        if ([int]$Arguments[2] -ne $script:disk.Number) { throw 'Disk number no longer available' }
        if ($script:cycleCount -and $script:cycleSupported -and $script:cycleWrongSerial) { throw 'ATA serial mismatch on returned drive' }
        if ($Arguments[-1] -ne 'ATA-FIXTURE') { throw 'serial mismatch' }
        return "NTH_STATE $($script:native/512) $($script:current/512)"
    }
    if ($Arguments -contains '--cycle-usb') {
        Assert-True $script:disk.IsOffline 'USB cycle attempted while disk online'
        Assert-True ($InputText -eq "CYCLE USB PHYSICALDRIVE$($script:disk.Number)") 'USB cycle confirmation did not match selected disk'
        $script:cycleCount++
        $script:events.Add('usb-cycle')
        if (!$script:cycleSupported) {
            $failure=[InvalidOperationException]::new('USB port cycle unsupported')
            $failure.Data['BackendExitCode']=122
            throw $failure
        }
        $script:current=$script:persistentBoundary
        if ($script:cycleWrongBoundary) { $script:current=$script:native }
        $script:persistentWrites=0
        $script:disk.Number=$script:afterCycleNumber
        if (!$script:cycleAcceptedNoRefresh) { $script:disk.Size=$script:current }
        if ($script:cycleWrongIdentity) { $script:disk.UniqueId='replacement-device' }
        if (!$script:cycleAcceptedNoRefresh) { $script:failAt='' }
    }
    if ($Arguments -contains '--restore-native') { $script:current = $script:native }
    if ($Arguments -contains '--create-hpa' -or $Arguments -contains '--conceal-session') {
        $position = [array]::IndexOf($Arguments, '--size-mib')
        $script:current = $script:native - ([UInt64]$Arguments[$position + 1] * 1MB)
        $script:events.Add('conceal-ata')
        if ($Arguments -contains '--create-hpa') {
            if ($script:persistentWrites -ge 1) { throw 'Persistent command rejected; power cycle required' }
            $script:persistentWrites++
            $script:persistentBoundary = $script:current
            $script:events.Add('persist-hidden')
        } else { $script:events.Add('session-hidden') }
    }
    if ($Arguments -contains '--remove-hpa') {
        if ($script:failAt -eq 'remove' -or $script:persistentWrites -ge 1) { throw 'Persistent removal rejected; power cycle required' }
        $script:persistentWrites++
        $script:persistentBoundary = $script:native
        $script:current = $script:native
        $script:events.Add('persist-native')
    }
    if ($Arguments -contains '--refresh-capacity') {
        $script:events.Add('capacity-refresh')
        if ($script:failAt -eq 'bridge') {
            $failure = [InvalidOperationException]::new('USB adapter SCSI capacity differs from ATA')
            $failure.Data['BackendExitCode'] = 106
            throw $failure
        }
        if ($script:failAt -eq 'refresh') { throw 'simulated driver refresh failure' }
        if ($script:failAt -ne 'stale') { $script:disk.Size = $script:current }
    }
    if ($Arguments -contains '--destroy-hpa') {
        if ($script:failAt -eq 'zero') { throw 'simulated zero verification failure' }
        $script:events.Add('zero-verified')
    }
    if ($Arguments -contains '--verify-zero-hpa') {
        $script:events.Add('zero-read-only')
        if ($script:zeroChanged) { throw 'Erased range changed; zero verification failed' }
    }
    if ($Store -and $Arguments -contains 'create') { $script:events.Add('create-direct') }
    if ($Store -and ($Arguments -contains 'verify' -or $Arguments -contains 'verify-for-close')) {
        $script:events.Add('verify-direct')
        if ($script:failAt -eq 'verify') { throw 'simulated filesystem verification failure' }
        if ($script:failAt -eq 'password') {
            $failure = [InvalidOperationException]::new('simulated password rejection')
            $failure.Data['PasswordRejected'] = $true
            throw $failure
        }
    }
    return 'PASS'
}
function Get-Disk {
    param($Number, $ErrorAction)
    $script:diskCalls++
    if ($script:diskCalls -ge $script:changeIdentityAt) { $script:disk.UniqueId='different-device' }
    if ($script:cycleCount -and $script:cycleSupported -and $script:cycleMissing) { return }
    if ($PSBoundParameters.ContainsKey('Number') -and [int]$Number -ne $script:disk.Number) { throw 'No disk at original number' }
    if (!$PSBoundParameters.ContainsKey('Number') -and $script:cycleCount -and $script:cycleDuplicate) { return @($script:disk,$script:disk) }
    return $script:disk
}
function Get-Partition {
    param($DiskNumber, $PartitionNumber, $ErrorAction)
    if ($script:disk.PartitionStyle -ne 'RAW') { return $script:part }
}
function Get-Volume {
    [CmdletBinding()]param([Parameter(ValueFromPipeline)]$InputObject)
    process { [pscustomobject]@{ FileSystem='NTFS'; HealthStatus='Healthy'; Path='volume-fixture'; DriveLetter='D' } }
}
function Get-CimInstance {
    param($Namespace, $ClassName, $ErrorAction)
    if ($script:encrypted) { [pscustomobject]@{ DeviceID='volume-fixture' } }
}
function Invoke-CimMethod {
    param($InputObject,$MethodName,$ErrorAction)
    [pscustomobject]@{ ReturnValue=0; ConversionStatus=1 }
}
function Get-PartitionSupportedSize {
    param($DiskNumber,$PartitionNumber,$ErrorAction)
    [pscustomobject]@{ SizeMin=$script:minimum; SizeMax=[UInt64]($script:native-$script:part.Offset) }
}
function Set-Disk {
    param($Number,$IsOffline,$ErrorAction)
    $script:events.Add("offline:$IsOffline")
    Assert-True ([int]$Number -eq $script:disk.Number) 'Set-Disk used a stale disk number'
    $script:disk.IsOffline=$IsOffline
}
function Update-Disk {
    param($Number,$ErrorAction)
    $script:events.Add('rescan')
    if ($script:failAt -eq 'online-stale' -and !$script:disk.IsOffline) { $script:disk.Size=$script:native }
}
function Start-Process { param($FilePath,$ArgumentList,$ErrorAction) $script:events.Add('explorer') }
function Resize-Partition {
    param($DiskNumber,$PartitionNumber,$Size,$ErrorAction)
    if ($script:disk.IsOffline -or $script:current -ne $script:native) { throw 'Resize attempted in invalid disk state' }
    if ($script:failAt -eq 'resize') { throw 'simulated resize failure' }
    $script:events.Add("resize:$Size")
    $script:part.Size=[UInt64]$Size
}
function Save-WorkflowStage {
    param($Number,$Serial,$Operation,$Stage,$HiddenMiB)
    $script:events.Add("stage:$Stage")
    $script:lastStageDisk=$Number
}
function Start-Sleep {
    param($Milliseconds)
    # Reconnect polling is simulated; only real filesystem lock retries wait.
    if ($Milliseconds -eq 25) { Microsoft.PowerShell.Utility\Start-Sleep -Milliseconds 25 }
    if ($Milliseconds -eq 1000 -and $script:manualReconnectAfter -gt 0) {
        $script:manualTicks++
        if ($script:manualTicks -eq $script:manualReconnectAfter) {
            $script:events.Add('manual-reconnect')
            $script:current=$script:persistentBoundary
            $script:disk.Number=$script:manualDiskNumber
            $script:disk.Size=$script:current
            $script:persistentWrites=0
            $script:failAt=''
        }
    }
}
function Assert-True($Condition,[string]$Message) { if (!$Condition) { throw $Message } }
function Expect-Failure([scriptblock]$Action,[string]$Pattern) {
    $failed=$false
    try { & $Action } catch { $failed=$true; Assert-True ($_.Exception.Message -match $Pattern) "Unexpected error: $_" }
    Assert-True $failed "Expected refusal: $Pattern"
}
function Run-Workflow([string]$Action,[UInt64]$Size=512,[bool]$Wait=$false) {
    Invoke-VaultWorkflow $Action 1 $Size 'ATA-FIXTURE' $true $Wait
}

Reset-Fixture
Invoke-VaultWorkflow Create 1 512 'ATA-FIXTURE' $true $false '' 2 5
Run-Workflow 'Close'
$unlockFile = Get-UnlockPolicyPath 'ATA-FIXTURE'
$target = Get-SessionTarget 'fixture' $script:native 512
$script:failAt = 'verify'
Expect-Failure { Run-Workflow 'Open' } 'simulated filesystem'
Assert-True ((Read-UnlockPolicy $unlockFile $target).Failures -eq 0) 'Unrelated failures counted as password guesses'
$script:failAt = ''
Run-Workflow 'Close' # Restore the initial boundary after the simulated I/O error.
$script:failAt = 'password'
Expect-Failure { Run-Workflow 'Open' } 'simulated password'
Assert-True ((Read-UnlockPolicy $unlockFile $target).Failures -eq 1) 'Password failure was not persisted'
Assert-True ($script:current -eq $script:native-512MB) 'Wrong password left the original HPA exposed'
Expect-Failure { Run-Workflow 'Open' } 'Vault unlock is locked until'
$script:failAt = ''
$script:events.Clear()
Expect-Failure { Run-Workflow 'Open' } 'Vault unlock is locked until'
Assert-True (!$script:events.Contains('verify-direct') -and
    !($script:events -like 'backend:--restore-native*')) 'A locked attempt reached exposure or verification'
$expired = Read-UnlockPolicy $unlockFile $target
$expired.Until = 1
Write-AtomicJson $unlockFile $expired
Run-Workflow 'Open'
$unlocked = Read-UnlockPolicy $unlockFile $target
Assert-True ($unlocked.Failures -eq 0 -and $unlocked.Until -eq 0) 'Successful unlock after cooldown did not reset the counter'
Run-Workflow 'Close'
$script:persistentWrites = 0 # Simulate a power cycle before removing the persistent boundary.
Run-Workflow 'Destroy'
Assert-True (!(Test-Path -LiteralPath $unlockFile)) 'Destroy left stale retry settings'

Reset-Fixture
Invoke-VaultWorkflow Create 1 512 'ATA-FIXTURE' $true $false '' 3 5 10
Run-Workflow 'Close'
$baseTime = 1800000000
$script:failAt = 'password'
foreach ($minute in @(0,9,10)) {
    $script:fixtureUnlockTime = $baseTime + $minute * 60
    Expect-Failure { Run-Workflow 'Open' } 'simulated password'
}
$windowPolicy = Read-UnlockPolicy $unlockFile $target
Assert-True ($windowPolicy.Version -eq 2 -and $windowPolicy.WindowMinutes -eq 10 -and
    $windowPolicy.Failures -eq 2 -and $windowPolicy.Until -eq 0 -and
    $windowPolicy.FailedAt[0] -eq ($baseTime + 9 * 60)) 'Attempt exactly at the cutoff should expire'
$script:fixtureUnlockTime = $baseTime + 11 * 60
Expect-Failure { Run-Workflow 'Open' } 'Vault unlock is locked until'
$windowPolicy = Read-UnlockPolicy $unlockFile $target
Assert-True ($windowPolicy.Until -eq ($baseTime + 16 * 60)) 'Lockout duration must be independent of the attempt window'
$script:failAt = ''
$script:fixtureUnlockTime = $baseTime + 15 * 60
Expect-Failure { Run-Workflow 'Open' } 'Vault unlock is locked until'
$script:fixtureUnlockTime = $baseTime + 16 * 60
Run-Workflow 'Open'
$windowPolicy = Read-UnlockPolicy $unlockFile $target
Assert-True ($windowPolicy.Failures -eq 0 -and $windowPolicy.Until -eq 0 -and
    $windowPolicy.FailedAt.Count -eq 0) 'Successful unlock after expiry must clear attempt timestamps'

Reset-Fixture
Run-Workflow 'Create'
Run-Workflow 'Close'
$script:failAt = 'password'
1..3 | ForEach-Object { Expect-Failure { Run-Workflow 'Open' } 'simulated password' }
Assert-True (!(Test-Path -LiteralPath $unlockFile)) 'Blank settings created a lockout policy'

Reset-Fixture
$script:fixtureUnlockTime = 1800000000
Run-Workflow 'Create'
$target = Get-SessionTarget 'fixture' $script:native 512
Expect-Failure { Invoke-VaultWorkflow Close 1 512 'ATA-FIXTURE' $true $false '' 0 0 0 5 ('A' * 64) } 'original exposed vault'
Invoke-VaultWorkflow Close 1 512 'ATA-FIXTURE' $true $false '' 0 0 0 5 $target
Assert-True ($script:current -eq $script:native-512MB -and !$script:events.Contains('zero-verified')) 'Tripwire should conceal without erasing'
$script:events.Clear()
Expect-Failure { Run-Workflow 'Open' } 'tripwire cooldown'
Assert-True (!($script:events -like 'backend:--restore-native*') -and !$script:events.Contains('verify-direct')) 'Tripwire cooldown allowed exposure'
$script:fixtureUnlockTime += 300
Run-Workflow 'Open'
Assert-True ($script:events.Contains('verify-direct')) 'Expired tripwire cooldown blocked legitimate opening'

Reset-Fixture
Run-Workflow 'Plan'
Assert-True (@($script:events | Where-Object { $_ -match '^(resize|offline|create-direct)' }).Count -eq 0) 'Plan mutated disk'
Assert-True ((Get-ShrinkTarget 60GB 512 1MB (60GB-1MB) 1GB) -eq (60GB-514MB)) 'Wrong aligned target/gap'

Reset-Fixture
$script:part.IsActive = $true
Expect-Failure { Run-Workflow 'Create' } 'Disk 1 partition 1 is marked active in the MBR'
Assert-True $script:disk.IsOffline 'Rejected Create did not leave the disk offline'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' -or $_ -eq 'create-direct' }).Count -eq 0) 'Active partition rejection reached resize or storage creation'

Reset-Fixture
$script:minimum=60GB-100MB
Expect-Failure { Run-Workflow 'Plan' } 'Insufficient shrinkable'
Assert-True (@($script:events | Where-Object { $_ -match '^(resize|offline|create-direct)' }).Count -eq 0) 'Refused plan mutated disk'

Reset-Fixture
Run-Workflow 'Create'
Assert-True ($script:part.Size -eq (60GB-514MB)) 'NTFS not shrunk by required amount'
Assert-True $script:disk.IsOffline 'Create must leave disk offline'
Assert-True ($script:events.IndexOf('create-direct') -gt $script:events.IndexOf("resize:$($script:part.Size)")) 'Create occurred before shrink'

Reset-Fixture
$script:part.Size=50GB
Run-Workflow 'Create'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 0) 'Unnecessary shrink'

Reset-Fixture
$script:failAt='resize'
Expect-Failure { Run-Workflow 'Create' } 'simulated resize'
Assert-True (!$script:events.Contains('create-direct')) 'Created vault after failed shrink'
Assert-True $script:disk.IsOffline 'Failed preparation did not leave disk offline'

Reset-Fixture
$script:current=$script:native-512MB
$script:part.Size=$script:native-514MB
Run-Workflow 'Destroy'
Assert-True ($script:part.Size -eq $script:native-1MB) 'Did not reclaim NTFS capacity'
Assert-True ($script:events.IndexOf("resize:$($script:part.Size)") -gt $script:events.IndexOf('zero-verified')) 'Extended before zero verification'
Assert-True (!$script:disk.IsOffline) 'Successful destruction did not bring volume online'

Reset-Fixture
$script:current=$script:native-64MB
Expect-Failure { Run-Workflow 'Destroy' } 'does not match'
Assert-True (@($script:events | Where-Object { $_ -like 'offline:*' }).Count -eq 0) 'Wrong-size destroy changed disk'

Reset-Fixture
$script:failAt='zero'
Expect-Failure { Run-Workflow 'Destroy' } 'simulated zero'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 0) 'Extended after failed wipe'
Assert-True $script:disk.IsOffline 'Failed wipe left disk online'

Reset-Fixture
$script:part.Size=50GB
$script:failAt='resize'
Expect-Failure { Run-Workflow 'Destroy' } 'simulated resize'
Assert-True ($script:events.Contains('zero-verified')) 'Expected verified wipe before failed extension'
Assert-True $script:disk.IsOffline 'Failed extension left disk online'

Reset-Fixture
$script:current=$script:native-512MB
Run-Workflow 'Open'
Assert-True $script:disk.IsOffline 'Open did not leave disk offline'
Assert-True ($script:events.Contains('verify-direct')) 'Open did not verify physical filesystem'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 0) 'Open resized partition'

# The adapter has restored the closed boundary and Windows put the disk online.
$key = Get-SessionTarget 'fixture' $script:native 512
$script:current = $script:native - 512MB
$script:disk.IsOffline = $false
$script:events.Clear()
$resumed = @(Invoke-VaultWorkflow Open 1 512 'ATA-FIXTURE' $true $false $key 6>&1)
Assert-True (($resumed -join "`n") -match "(?m)^NTH_SESSION_TARGET $key\r?$") 'Resume did not return the verified original target'
Assert-True ($script:disk.IsOffline -and $script:current -eq $script:native -and $script:events.Contains('verify-direct')) 'Resume did not verify the reopened store'
foreach ($reason in @('identity','capacity','size','closed','boundary')) {
    Reset-Fixture
    $size = 512
    switch ($reason) {
        'identity' { $script:disk.UniqueId = 'new-device' }
        'capacity' { $script:native += 1MB; $script:current = $script:native }
        'size' { $size = 64 }
        'closed' { Write-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native 512 'Hidden' }
        'boundary' { $script:current -= 64MB }
    }
    Expect-Failure { Invoke-VaultWorkflow Open 1 $size 'ATA-FIXTURE' $true $false $key } 'Session recovery refused|does not match the active HPA'
    Assert-True (@($script:events | Where-Object { $_ -match '^(offline:|backend:--restore-native|verify-direct)' }).Count -eq 0) "Unsafe resume touched disk: $reason"
}

# Open derives its bounds from ATA, regardless of the creation field (including
# blank/zero GUI input). Verification and subsequent Close must use that size.
foreach ($requestedSize in @(0,64,512,131071)) {
    Reset-Fixture
    $script:current=$script:native-150MB
    $openOutput = @(Run-Workflow 'Open' $requestedSize 6>&1)
    Assert-True (($openOutput -join "`n") -match '(?m)^NTH_VAULT_SIZE_MIB 150\r?$') 'Open did not publish verified detected size'
    Assert-True ($script:events.Contains('backend:--disk 1 --size-mib 150 --serial ATA-FIXTURE verify')) 'Open used the input size instead of the ATA boundary'
    Assert-True (@($script:events | Where-Object { $_ -match '^(resize:|zero-verified|create-direct|persist-)' }).Count -eq 0) 'Size detection modified data, partitions or persistent capacity'
}

Reset-Fixture
$script:current=$script:native-150MB
Write-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native 150 'Hidden'
Run-Workflow 'Open' 64
Assert-True ((Read-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native).Exposed) 'Detected Open lost temporary exposure receipt'
Run-Workflow 'Open' 0 # Already exposed: recover from the matching receipt.
Run-Workflow 'Close' 150
Assert-True ($script:current -eq $script:native-150MB) 'Close did not preserve the detected boundary'
Assert-True (!$script:events.Contains('persist-hidden')) 'Detected Open/Close rewrote the saved persistent boundary'

foreach ($scenario in @('missing','native-receipt','conflict','fractional','unsupported','wrong-identity')) {
    Reset-Fixture
    switch ($scenario) {
        'missing' { $pattern='Cannot detect the HPA size' }
        'native-receipt' { Write-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native 0 'Native'; $pattern='Cannot detect the HPA size' }
        'conflict' { $script:current=$script:native-150MB; Write-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native 64 'Hidden'; $pattern='conflicts' }
        'fractional' { $script:current=$script:native-150MB-512; $pattern='whole-MiB' }
        'unsupported' { $script:native=200GB; $script:current=$script:native-131072MB; $pattern='whole-MiB' }
        'wrong-identity' { Write-HpaPolicy 'ATA-FIXTURE' 'another-drive' $script:native 150 'Hidden'; $pattern='policy does not match' }
    }
    Expect-Failure { Run-Workflow 'Open' 150 } $pattern
    Assert-True (@($script:events | Where-Object { $_ -match '^(offline:|resize:|verify-direct|backend:--restore-native)' }).Count -eq 0) "Ambiguous detection changed the disk: $scenario"
}

foreach ($changeAt in @(2,3,5)) {
    Reset-Fixture
    $script:current=$script:native-150MB
    $script:changeCapacityAt=$changeAt
    $openOutput = [System.Collections.Generic.List[string]]::new()
    Expect-Failure { Run-Workflow 'Open' 64 6>&1 | ForEach-Object { $openOutput.Add("$_") } } 'capacity changed'
    Assert-True (($openOutput -join "`n") -notmatch 'NTH_VAULT_SIZE_MIB') 'Published size after a changed ATA boundary'
    Assert-True (@($script:events | Where-Object { $_ -match '^(resize:|create-direct|zero-verified|persist-)' }).Count -eq 0) 'Changed boundary triggered a data or persistent write'
}

Reset-Fixture
$script:current=$script:native-150MB
$script:failAt='verify'
$openOutput = [System.Collections.Generic.List[string]]::new()
Expect-Failure { Run-Workflow 'Open' 64 6>&1 | ForEach-Object { $openOutput.Add("$_") } } 'filesystem verification failure'
Assert-True $script:disk.IsOffline 'Failed detected vault verification left the disk online'
Assert-True (($openOutput -join "`n") -notmatch 'NTH_VAULT_SIZE_MIB') 'Published an unverified detected size'

Reset-Fixture
$script:disk.PartitionStyle='GPT'
Expect-Failure { Run-Workflow 'Create' } 'RAW/MBR'
Reset-Fixture
$script:encrypted=$true
Expect-Failure { Run-Workflow 'Create' } 'Encrypted'
Assert-True (!$script:events.Contains('create-direct')) 'Encrypted volume was modified'
Reset-Fixture
$script:disk.IsSystem=$true
Expect-Failure { Run-Workflow 'Create' } 'non-system'
Reset-Fixture
$script:changeIdentityAt=2
Expect-Failure { Run-Workflow 'Create' } 'identity changed'
Assert-True (@($script:events | Where-Object { $_ -like 'offline:*' }).Count -eq 0) 'Changed device was mutated'
Reset-Fixture
$script:disk.Size=$script:native-64MB
Expect-Failure { Run-Workflow 'Create' } 'capacity does not match'
Assert-True (!$script:events.Contains('create-direct')) 'Stale capacity was ignored'
Reset-Fixture
$script:disk.PartitionStyle='RAW'
Run-Workflow 'Create'
Assert-True ($script:events.Contains('create-direct')) 'RAW creation missing'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 0) 'RAW drive resized'

# Successful close must refresh a stale native-sized Windows cache before online.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:disk.IsOffline=$true
Run-Workflow 'Close'
Assert-True ($script:current -eq $script:native-512MB) 'Close did not enable the HPA'
Assert-True ($script:persistentBoundary -eq $script:current) 'Close did not save persistent concealment'
Assert-True ($script:disk.Size -eq $script:current) 'Windows retained native capacity after close'
Assert-True (!$script:disk.IsOffline) 'Verified close did not bring NTFS online'
Assert-True ($script:events.IndexOf('capacity-refresh') -gt $script:events.IndexOf('conceal-ata')) 'Capacity refresh happened before SET MAX'
Assert-True ($script:events.IndexOf('offline:False') -gt $script:events.IndexOf('capacity-refresh')) 'NTFS brought online before refresh'
Assert-True (!$script:events.Contains('explorer')) 'Close unexpectedly opened Explorer'

# Retry after ATA succeeded but Windows concealment did not: no second SET MAX.
$script:events.Clear()
$script:disk.IsOffline=$true
$script:disk.Size=$script:native
Run-Workflow 'Close'
Assert-True (!$script:events.Contains('conceal-ata')) 'Close retry unnecessarily reissued SET MAX'
Assert-True ($script:disk.Size -eq $script:current) 'Close retry did not refresh capacity'

# Opening must leave the non-volatile boundary intact; repeat close must not
# consume a second persistent command, which this emulated drive rejects.
Run-Workflow 'Open'
Assert-True ($script:current -eq $script:native) 'Open did not temporarily expose native ATA capacity'
Assert-True ($script:persistentBoundary -eq $script:native-512MB) 'Open erased persistent concealment'
Run-Workflow 'Close'
Assert-True ($script:persistentWrites -eq 1) 'Repeated editing rewrote persistent configuration'
Assert-True ($script:events.Contains('session-hidden')) 'Close did not reapply the active session boundary'

# A power cycle restores the saved boundary. Windows may cache that smaller
# capacity while native ATA access is temporarily open: no online transition.
$script:current = $script:persistentBoundary
$script:persistentWrites = 0
$script:disk.Size = $script:current
$script:events.Clear()
Run-Workflow 'Open'
Assert-True ($script:disk.Size -lt $script:current) 'Fixture did not preserve the bridge cached limit'
Assert-True ($script:events.Contains('verify-direct')) 'Temporary ATA exposure did not open the bounded store'
Assert-True (!$script:events.Contains('capacity-refresh') -and !$script:events.Contains('offline:False')) 'Open depends on SCSI capacity or brought NTFS online'
Run-Workflow 'Close'
Assert-True ($script:persistentWrites -eq 0) 'Reconnected session unnecessarily rewrote the saved boundary'

# Upgrade an active v0.4 volatile boundary: equal current size is not evidence
# of persistence. It must be exposed, checked and explicitly saved once.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:current=$script:native-512MB
Run-Workflow 'Close'
Assert-True ($script:events.Contains('persist-hidden')) 'Volatile HPA was incorrectly assumed persistent'
Assert-True ($script:events.Contains('verify-direct')) 'Migration skipped vault verification'

# Native currently visible after Open is not proof that persistent concealment
# was removed. Destruction must clear it after wiping and before extension.
Run-Workflow 'Open'
$script:persistentWrites=0 # emulate a fresh configuration window
$script:events.Clear()
Run-Workflow 'Destroy'
Assert-True ($script:events.Contains('persist-native')) 'Destroy skipped non-volatile native restoration'
Assert-True ($script:events.IndexOf('persist-native') -gt $script:events.IndexOf('zero-verified')) 'Persistent removal preceded verified zeroing'
Assert-True ($script:events.IndexOf('offline:False') -gt $script:events.IndexOf('persist-native')) 'Online/extension preceded persistent removal'
Assert-True ((Read-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native).Mode -eq 'Native') 'Destroy retained hidden policy receipt'

# Destruction retry after the adapter caches the smaller size must reuse the
# accepted permanent native setting and must never extend before reconnection.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:current=$script:native-512MB
$script:failAt='bridge'
Expect-Failure { Run-Workflow 'Destroy' } 'capacity|reconnection'
Assert-True ($script:events.Contains('persist-native')) 'Destroy did not persist native capacity before reconnect'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 0) 'Destroy extended while bridge capacity differed'
$script:failAt=''
$script:current=$script:persistentBoundary
$script:disk.Size=$script:current
$script:persistentWrites=0
$script:events.Clear()
Run-Workflow 'Destroy'
Assert-True (!$script:events.Contains('persist-native')) 'Destroy reconnect retry unnecessarily rewrote persistent native setting'
Assert-True (!$script:events.Contains('zero-verified')) 'Destroy reconnect retry unnecessarily erased the range again'
Assert-True ($script:events.Contains('zero-read-only')) 'Reclamation retry skipped fresh read-only zero verification'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 1) 'Destroy retry did not reclaim capacity'

# A closed receipt plus native current capacity is not proof of persistence:
# simulate firmware ignoring a persistent setting across a power cycle.
Reset-Fixture
$script:part.Size=$script:native-514MB
Write-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native 512 'Hidden'
Run-Workflow 'Close'
Assert-True ($script:events.Contains('persist-hidden')) 'Missing persistent boundary silently became a volatile-only close'

# Bringing an exposed persistent vault online must route through Close first.
Run-Workflow 'Open'
Expect-Failure { Run-Workflow 'Online' } 'temporarily exposed'
Assert-True $script:disk.IsOffline 'Recovery online exposed a persistent vault'

Reset-Fixture
$script:part.Size=$script:native-514MB
$script:failAt='remove'
Expect-Failure { Run-Workflow 'Destroy' } 'Persistent removal rejected'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 0) 'Extended while persistent HPA removal failed'
Assert-True $script:disk.IsOffline 'Failed persistent removal left drive online'

# Mismatched receipts must never authorize a temporary-only close.
Reset-Fixture
Write-HpaPolicy 'OTHER-SERIAL' 'fixture' $script:native 512 'Hidden'
Expect-Failure { Run-Workflow 'Close' } 'policy does not match'
Assert-True (!$script:events.Contains('conceal-ata')) 'Mismatched policy changed drive capacity'

foreach ($failure in @('bridge','refresh','stale','online-stale')) {
    Reset-Fixture
    $script:part.Size=$script:native-514MB
    $script:disk.IsOffline=$true
    $script:failAt=$failure
    Expect-Failure { Run-Workflow 'Close' } 'capacity|refresh'
    Assert-True $script:disk.IsOffline 'Capacity failure did not leave the drive offline'
    Assert-True (!$script:events.Contains('explorer')) 'Explorer opened after failed capacity verification'
    Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 0) 'Close failure resized the partition'
    Assert-True (@($script:events | Where-Object { $_ -like 'stage:Complete:*' }).Count -eq 0) 'Close failure reported complete concealment'
    if ($failure -ne 'online-stale') {
        Assert-True (!$script:events.Contains('offline:False')) 'Unverified capacity was brought online'
    }
    if ($failure -eq 'bridge') {
        Assert-True ($script:cycleCount -eq 1) 'Unsupported adapter must receive at most one auto cycle attempt'
        Assert-True ((Read-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native).Mode -eq 'Hidden') 'Adapter mismatch lost the persistent command receipt'
        Assert-True (@($script:events | Where-Object { $_ -like 'stage:Reconnect required*' }).Count -eq 1) 'Missing reconnect/retry state'
        $script:failAt=''
        $script:current=$script:persistentBoundary
        $script:disk.Size=$script:current
        $script:persistentWrites=0
        $script:events.Clear()
        Run-Workflow 'Close'
        Assert-True (!$script:events.Contains('conceal-ata')) 'Reconnect verification rewrote HPA'
        Assert-True (!$script:disk.IsOffline) 'Reconnect verification did not restore NTFS access'
    }
}

Reset-Fixture
$script:current=$script:native-64MB
Expect-Failure { Run-Workflow 'Close' } 'does not match'
Assert-True (!$script:events.Contains('conceal-ata')) 'Wrong-size close changed capacity'

Reset-Fixture
$script:current=$script:native-512MB
$script:disk.IsOffline=$true
Run-Workflow 'Online'
Assert-True ($script:disk.Size -eq $script:current) 'Recovery online skipped capacity refresh'
Assert-True (!$script:events.Contains('conceal-ata')) 'Recovery online changed ATA capacity'

# A supported port cycle completes initial concealment without user reconnection,
# including a changed disk number. No second SET MAX or format is permitted.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:failAt='bridge'
$script:cycleSupported=$true
$script:afterCycleNumber=4
Run-Workflow 'Close'
Assert-True ($script:cycleCount -eq 1) 'Expected exactly one automatic port cycle'
Assert-True ($script:disk.Number -eq 4 -and !$script:disk.IsOffline) 'Auto cycle did not resume on the re-identified disk'
Assert-True ($script:lastStageDisk -eq 4) 'Workflow retained the old disk number after USB cycle'
Assert-True ($script:events.IndexOf('usb-cycle') -gt $script:events.IndexOf('persist-hidden')) 'USB port cycled before persistent boundary was accepted'
Assert-True ($script:events.IndexOf('offline:False') -gt $script:events.IndexOf('usb-cycle')) 'Disk online before USB re-identification'
Assert-True (@($script:events | Where-Object { $_ -eq 'persist-hidden' }).Count -eq 1) 'Auto refresh rewrote persistent boundary'

# Reclamation can likewise refresh the native-size report after permanent removal.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:current=$script:native-512MB
$script:failAt='bridge'
$script:cycleSupported=$true
$script:afterCycleNumber=5
Run-Workflow 'Destroy'
Assert-True ($script:cycleCount -eq 1 -and !$script:disk.IsOffline) 'Reclamation did not complete automatic refresh'
Assert-True ($script:events.IndexOf('usb-cycle') -gt $script:events.IndexOf('persist-native')) 'Reclamation cycled before permanent HPA removal'
Assert-True ($script:part.Size -eq $script:native-$script:part.Offset) 'Reclamation failed to extend after verified automatic refresh'

# Never retry an unexpected persistent boundary, guess an ambiguous/replaced disk,
# loop USB resets, or proceed online if the selected device does not return.
foreach ($mode in @('boundary','identity','serial','missing','duplicate')) {
    Reset-Fixture
    $script:part.Size=$script:native-514MB
    $script:failAt='bridge'
    $script:cycleSupported=$true
    $script:cycleWrongBoundary=$mode -eq 'boundary'
    $script:cycleWrongIdentity=$mode -eq 'identity'
    $script:cycleWrongSerial=$mode -eq 'serial'
    $script:cycleMissing=$mode -eq 'missing'
    $script:cycleDuplicate=$mode -eq 'duplicate'
    Expect-Failure { Run-Workflow 'Close' } 'capacity|Ambiguous'
    Assert-True ($script:cycleCount -eq 1) 'Failed auto refresh repeatedly reset USB'
    Assert-True (!$script:events.Contains('offline:False')) 'Failed rediscovery brought a disk online'
    Assert-True (!$script:events.Contains('explorer')) 'Failed rediscovery opened Explorer'
    Assert-True (@($script:events | Where-Object { $_ -eq 'persist-hidden' }).Count -eq 1) 'Unexpected return caused a second persistent command'
}

# Rejected persistent removal does not qualify for any automatic USB action.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:failAt='remove'
$script:cycleSupported=$true
Expect-Failure { Run-Workflow 'Destroy' } 'Persistent removal rejected'
Assert-True ($script:cycleCount -eq 0) 'USB cycle attempted after rejected persistent change'

# Reproduce the actual adapter: port cycle accepted, smaller SCSI size retained,
# then a real power reconnection restores native reporting. Finish in one workflow.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:current=$script:native-512MB
$script:disk.Size=$script:current
$script:failAt='bridge'
$script:cycleSupported=$true
$script:cycleAcceptedNoRefresh=$true
$script:manualReconnectAfter=2
Run-Workflow -Action 'Destroy' -Wait $true
Assert-True ($script:events.Contains('manual-reconnect')) 'No simulated physical reconnect occurred'
Assert-True ($script:cycleCount -eq 1) 'Manual fallback repeated USB cycling'
Assert-True (@($script:events | Where-Object { $_ -eq 'zero-verified' }).Count -eq 1) 'Reconnection restarted erasure'
Assert-True ($script:events.IndexOf('zero-read-only') -gt $script:events.IndexOf('manual-reconnect')) 'Reconnected range was not freshly verified before extension'
Assert-True ($script:lastStageDisk -eq 6 -and !$script:disk.IsOffline) 'Reclamation did not resume using the returned identity/number'
Assert-True ($script:part.Size -eq $script:native-$script:part.Offset) 'Same workflow did not extend NTFS after manual reconnect'
Assert-True ((Read-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native).ReclaimMiB -eq 0) 'Completed reclamation retained pending checkpoint'

# Timeout leaves a durable receipt. Wrong size and changed data cannot authorize
# another wipe or extension; a correct retry resumes with read-only verification.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:failAt='bridge'
Expect-Failure { Run-Workflow -Action 'Destroy' -Wait $true } 'capacity'
Assert-True ((Read-HpaPolicy 'ATA-FIXTURE' 'fixture' $script:native).ReclaimMiB -eq 512) 'Timeout lost reclamation checkpoint'
$script:failAt=''
$script:events.Clear()
Expect-Failure { Run-Workflow 'Destroy' 64 } 'Reclamation is pending'
Assert-True (!$script:events.Contains('zero-verified')) 'Wrong checkpoint size caused another erase'
$script:zeroChanged=$true
Expect-Failure { Run-Workflow 'Destroy' } 'zero verification failed'
Assert-True (!$script:events.Contains('zero-verified')) 'Changed erased data was overwritten during resume'
Assert-True (@($script:events | Where-Object { $_ -like 'resize:*' }).Count -eq 0) 'Changed erased data was reclaimed without verification'
$script:zeroChanged=$false
$script:events.Clear()
Run-Workflow 'Destroy'
Assert-True ($script:events.Contains('zero-read-only') -and !$script:events.Contains('zero-verified')) 'Correct resume did not use verification-only path'

# Initial concealment has the same wait-and-resume behaviour when hardware needs
# actual power loss. This must not become another persistent SET MAX command.
Reset-Fixture
$script:part.Size=$script:native-514MB
$script:failAt='bridge'
$script:cycleSupported=$true
$script:cycleAcceptedNoRefresh=$true
$script:manualReconnectAfter=1
Run-Workflow -Action 'Close' -Wait $true
Assert-True ($script:lastStageDisk -eq 6 -and !$script:disk.IsOffline) 'Close did not resume after manual reconnect'
Assert-True (@($script:events | Where-Object { $_ -eq 'persist-hidden' }).Count -eq 1) 'Close wait resent persistent SET MAX'

if (Test-Path -LiteralPath $script:policyFile) { Remove-Item -LiteralPath $script:policyFile -Force }
Write-Host 'ALL WORKFLOW TESTS PASSED - automatic vault size detection, persistent lifecycle, USB cycle, reconnect auto-resume, checkpoints, resize and failures'
