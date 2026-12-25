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
    you restart: it first puts the kept file back.

    Undo (elevated, then restart). Pick what you want back:
    - The previous capture driver: rename Dll0508Capture.sys to another name,
      then rename the kept .old-<time> file to Dll0508Capture.sys.
    - No capture driver, only Dell's: tools\rollback-capture-check.ps1.
    - Everything as before: the restore point, also from Windows recovery if
      the PC cannot start.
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
    if (-not (Test-Path $target)) {
        # An earlier run may have been killed between the two renames.
        $kept = Get-ChildItem "$target.old-*" -File | Sort-Object Name | Select-Object -Last 1
        if (-not $kept) { throw 'Dll0508Capture.sys is not installed' }
        Move-Item $kept.FullName $target
        Write-Log "RECOVERED=$($kept.Name)"
    }
    if (-not ((bcdedit.exe /enum '{current}' | Out-String) -match 'testsigning\s+Yes')) { throw 'Test signing is off' }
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
    Write-Log "OLD_FILE=$old"
    # finally, not catch: Ctrl+C skips catch blocks, and the driver file must
    # never be left missing. .NET calls also work while PowerShell is stopping.
    $swapped = $false
    try {
        Move-Item $target $old
        Move-Item $staged $target
        Test-Driver $target
        $swapped = $true
    } finally {
        if (-not $swapped -and [IO.File]::Exists($old)) {
            if ([IO.File]::Exists($target)) { [IO.File]::Delete($target) }
            [IO.File]::Move($old, $target)
            [IO.File]::AppendAllText($Log, "$([DateTime]::Now.ToString('s')) SWAP_REVERTED`r`n")
        }
    }
    Write-Log 'RESULT=OK_RESTART_NEEDED'
} catch {
    Write-Log "RESULT=FAILED $($_.Exception.Message)"
    exit 1
}
