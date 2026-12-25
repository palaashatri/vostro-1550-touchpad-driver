<#
.SYNOPSIS
    Post-reboot check for the M1 capture-only filter installed below ApfiltrService.
    Writes results to evidence/capture-check.log; does NOT send pad commands.
#>
$ErrorActionPreference = 'Continue'
$log = Join-Path (Split-Path $PSScriptRoot -Parent) 'evidence\capture-check.log'
$lines = @()
function Add($s) { $script:lines += $s; Write-Host $s }

Add ("=== M1 capture check {0} ===" -f (Get-Date -Format o))
Add ("testsigning: " + ((bcdedit /enum '{current}' | Select-String 'testsigning') -join ' '))
Add ("UpperFilters: " + ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\DLL0508\4&2fabce83&0' -Name UpperFilters -ErrorAction SilentlyContinue).UpperFilters -join ','))
Add ("service: " + ((sc.exe query Dll0508Capture | Select-String 'STATE') -join ' '))
if ((sc.exe query Dll0508Capture | Select-String 'RUNNING') -eq $null) {
    Add 'starting Dll0508Capture service...'
    Add ((sc.exe start Dll0508Capture) -join ' ')
}
Add ('capture device: ' + $(if (Test-Path '\\.\Dll0508Capture') { 'present' } else { 'opened by recorder below' }))
$root = Split-Path $PSScriptRoot -Parent
& (Join-Path $PSScriptRoot 'capture-pad.ps1') -Output (Join-Path $root 'tests\fixtures\capture-check.bin') -DurationSeconds 5 2>&1 | ForEach-Object { Add $_ }
Add ("=== end ===" )
$lines | Set-Content $log -Encoding UTF8
