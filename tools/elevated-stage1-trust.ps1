<#
    Stage 1 (elevated): trust the test certificate on this machine and
    enable test signing. REQUIRES A REBOOT to take effect.
    Log: tools\stage1.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$thumb = (Get-Content "$root\tools\build-check\cert-thumbprint.txt").Trim()
$cer = "$root\tools\build-check\test-cert.cer"

Start-Transcript -Path "$root\tools\stage1.log" -Force
Write-Host "Stage1 started $(Get-Date -Format o), thumbprint=$thumb"

$cert = Get-ChildItem Cert:\CurrentUser\My\$thumb -ErrorAction Stop
Export-Certificate -Cert $cert -FilePath $cer | Out-Null
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
Write-Host 'Certificate imported to LocalMachine Root + TrustedPublisher.'

bcdedit /set testsigning on
Write-Host "bcdedit exit: $LASTEXITCODE"
bcdedit /enum '{current}' | Select-String 'testsigning'
Write-Host 'REBOOT REQUIRED for test signing to take effect.'
Write-Host "Stage1 finished $(Get-Date -Format o)"
Stop-Transcript
