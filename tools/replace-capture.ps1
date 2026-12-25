<#
.SYNOPSIS
    Replace the installed Dll0508Capture.sys with a newer signed CI build.
    Run elevated. Restart Windows afterwards to load the new file.

.DESCRIPTION
    Order matters: checks first, then a verified System Restore point, then the
    file swap. If any check or the restore point fails, nothing is changed.
    The old file is kept as Dll0508Capture.sys.old-<time>. UpperFilters and
    services are not touched, so Dell's ApfiltrService stays the active driver.

    If a run is killed between the two renames, run the script again before
    you restart: it puts the kept file back, unless that is a known unsafe
    build, and then installs the new one. If it cannot, and the driver file is
    still missing, run tools\rollback-capture-check.ps1 before you restart.

    Undo (elevated, then restart):
    - tools\rollback-capture-check.ps1 removes the capture driver and leaves
      only Dell's. Use this one if in doubt.
    - The restore point puts everything back, also from Windows recovery if the
      PC cannot start. If that brings back an unsafe build, do not record with
      it: run this script again, or the rollback.
    Do not rename a kept .old-<time> file back by hand. Builds from before
    2026-12-25 overflow a kernel buffer when a recording reads a full buffer.
#>
param(
    [Parameter(Mandatory = $true)][string]$NewSys,
    [Parameter(Mandatory = $true)][string]$Sha256,
    [Parameter(Mandatory = $true)][string]$Log
)
$ErrorActionPreference = 'Stop'
$thumbprint = '70BB34AF7FD61B8E116CD555737D03CA1EAFEA7C'
$target = Join-Path $env:SystemRoot 'System32\drivers\Dll0508Capture.sys'
$srKey = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\SystemRestore'
$freqName = 'SystemRestorePointCreationFrequency'
$staged = "$target.new"
# Installed builds with the kernel buffer overflow. Never install these; one is
# only kept when it is the current file and a swap fails.
$unsafe = @('459E493F1EA172BA02FECE35DDDA8A527FA160565E3B0A4E8828510551BBB6C5')
# One path for Out-File and .NET, which resolve relative paths differently.
$Log = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Log)
$lock = $null

function Write-Log([string]$Text) { "$(Get-Date -Format s) $Text" | Out-File $Log -Append -Encoding utf8 }

function Test-Driver([string]$Path) {
    if ((Get-FileHash $Path -Algorithm SHA256).Hash -ne $Sha256) { throw "Hash mismatch: $Path" }
    $sig = Get-AuthenticodeSignature $Path
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Thumbprint -ne $thumbprint) {
        throw "Signature not valid for the project certificate: $($sig.Status)"
    }
}

try {
    $id = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not $id.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Not elevated' }
    # One run at a time: runs share the staging file and undo each other's swap.
    $mutex = New-Object Threading.Mutex($false, 'Global\Dll0508CaptureReplace')
    try { $owned = $mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $owned = $true }
    if (-not $owned) { throw 'Another replacement is running' }
    $lock = $mutex
    if (-not (Test-Path $target)) {
        # An earlier run may have been killed between the two renames.
        $kept = Get-ChildItem "$target.old-*" -File | Sort-Object Name | Select-Object -Last 1
        if (-not $kept) { throw 'Dll0508Capture.sys is not installed' }
        if ($unsafe -contains (Get-FileHash $kept.FullName -Algorithm SHA256).Hash) {
            Write-Log "KEPT_FILE_UNSAFE=$($kept.Name) (not put back)"
        } else {
            Move-Item $kept.FullName $target
            Write-Log "RECOVERED=$($kept.Name)"
        }
    }
    if (-not ((bcdedit.exe /enum '{current}' | Out-String) -match 'testsigning\s+Yes')) { throw 'Test signing is off' }
    if ($unsafe -contains $Sha256) { throw 'This build has the kernel buffer overflow' }
    Test-Driver $NewSys
    Write-Log 'CHECKS_OK'

    # Windows skips a restore point made within 24 h of the last one unless
    # this value is 0. Set it only for this call and put it back afterwards.
    $before = @(Get-ComputerRestorePoint | ForEach-Object SequenceNumber)
    $oldFreq = (Get-ItemProperty $srKey -Name $freqName -ErrorAction SilentlyContinue).$freqName
    try {
        Set-ItemProperty $srKey -Name $freqName -Value 0 -Type DWord
        Checkpoint-Computer -Description 'Before Dll0508Capture replacement' -RestorePointType DEVICE_DRIVER_INSTALL
    } finally {
        if ($null -eq $oldFreq) { Remove-ItemProperty $srKey -Name $freqName -ErrorAction SilentlyContinue }
        else { Set-ItemProperty $srKey -Name $freqName -Value $oldFreq -Type DWord }
    }
    $new = @(Get-ComputerRestorePoint | Where-Object { $before -notcontains $_.SequenceNumber -and $_.Description -eq 'Before Dll0508Capture replacement' })
    if ($new.Count -lt 1) { throw 'Restore point was not created' }
    Write-Log "RESTORE_POINT=$($new[-1].SequenceNumber)"

    # A loaded driver file can be renamed but not overwritten.
    Copy-Item $NewSys $staged -Force
    Test-Driver $staged
    $old = "$target.old-$(Get-Date -Format yyyyMMdd-HHmmss)"
    if ([IO.File]::Exists($old)) { throw "Backup name already in use: $old" }
    $hadTarget = [IO.File]::Exists($target)
    if ($hadTarget) { Write-Log "OLD_FILE=$old" }
    # finally, not catch: Ctrl+C skips catch blocks, and the driver file must
    # never be left missing. .NET calls also work while PowerShell is stopping.
    $swapped = $false
    try {
        if ($hadTarget) { Move-Item $target $old }
        Move-Item $staged $target
        Test-Driver $target
        $swapped = $true
    } finally {
        if (-not $swapped -and [IO.File]::Exists($old)) {
            if ([IO.File]::Exists($target)) { [IO.File]::Delete($target) }
            [IO.File]::Move($old, $target)
            [IO.File]::AppendAllText($Log, "$([DateTime]::Now.ToString('s')) SWAP_REVERTED`r`n")
        } elseif (-not $swapped -and -not $hadTarget -and [IO.File]::Exists($target)) {
            [IO.File]::Delete($target) # the new file did not pass its last check
        }
    }
    Write-Log 'RESULT=OK_RESTART_NEEDED'
} catch {
    Write-Log "RESULT=FAILED $($_.Exception.Message)"
    if ($lock -and -not [IO.File]::Exists($target)) {
        Write-Log 'DRIVER_FILE_MISSING: run tools\rollback-capture-check.ps1 before you restart'
    }
    exit 1
} finally {
    if ($lock) { $lock.ReleaseMutex() }
}
