<#  Switches a Raspberry Pi 5 running Windows from rpi5-uefi to RasPutWin's graphics driver.
    Nothing else is replaced except the mailbox driver, which gains one request.
      -Remove   go back to the previous graphics driver
      -Keep     keep it: stops the start-up check that would undo it automatically
      -Check    used by the start-up task  #>
param([switch]$Remove, [switch]$Keep, [switch]$Check)
$ErrorActionPreference = 'Stop'
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') { throw 'Run this on the Raspberry Pi 5.' }
if (!([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators')) { throw 'Run this as administrator.' }
$here = $PSScriptRoot
$log = Join-Path $here 'graphics-log.txt'
$task = 'Pi5GraphicsCheck'
$count = Join-Path $here 'starts.txt'
$display = 'ACPI\RPI1001\0'
$gpu = 'ACPI\RPI1000\0'
function Say($text) { $line = "$(Get-Date -Format s) $text"; Add-Content $log $line; Write-Host $line }
function Run($exe, [string[]]$arguments) {
    $o = & $exe @arguments 2>&1; $code = $LASTEXITCODE
    Say "$exe $($arguments -join ' ') -> $code"
    if ($code -notin 0, 259, 3010) { Say ($o -join ' | '); throw "$exe failed ($code)" }
}
function Problem { [int](Get-PnpDeviceProperty -InstanceId $display -KeyName DEVPKEY_Device_ProblemCode).Data }
function Service { (Get-PnpDeviceProperty -InstanceId $display -KeyName DEVPKEY_Device_Service).Data }
function Undo {
    Say 'Going back to the previous graphics driver'
    Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
    & pnputil /enable-device $gpu | Out-Null
    # The kept package is staged first, so the display always has a driver to return to.
    $old = Join-Path $here 'previous\pi5graphics.inf'
    if (Test-Path $old) { & pnputil /add-driver $old | Out-Null }
    foreach ($d in Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -eq 'vc7km.inf' }) {
        & pnputil /delete-driver $d.Driver /uninstall /force | Out-Null
        Say "removed $($d.Driver) -> $LASTEXITCODE"
    }
    & pnputil /scan-devices | Out-Null
}

if ($Check) {
    # Two starts in a row that never reached a working picture undo the change.
    $n = 0; if (Test-Path $count) { $n = [int](Get-Content $count) }
    $n++; Set-Content $count $n
    Say "start $n, service $(Service), problem $(Problem)"
    if ($n -ge 3) { Undo; shutdown /r /t 5; return }
    Start-Sleep -Seconds 90
    if ((Service) -ne 'vc7km' -or (Problem) -ne 0) { Say "not working: service $(Service), problem $(Problem)"; Undo; shutdown /r /t 5; return }
    Set-Content $count 0
    Say 'working'
    return
}
if ($Keep) { Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue; Say 'kept'; return }
if ($Remove) { Undo; Say 'Restart Windows to finish.'; return }

foreach ($f in 'vc7km\vc7km.inf', 'pi5-mailbox\pi5mailbox.inf', 'previous\pi5graphics.inf') {
    if (!(Test-Path (Join-Path $here $f))) { throw "Missing $f" }
}
if (!(Get-PnpDevice -InstanceId $display -ErrorAction SilentlyContinue) -or !(Get-PnpDevice -InstanceId $gpu -ErrorAction SilentlyContinue)) {
    throw 'This Windows does not use the rpi5-uefi firmware.'
}
foreach ($cer in Get-ChildItem $here -Filter *.cer) {
    foreach ($store in 'Root', 'TrustedPublisher') { Import-Certificate $cer.FullName -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null }
}
# Staged and trusted before anything changes, so a bad package stops here.
Run pnputil '/add-driver', (Join-Path $here 'previous\pi5graphics.inf')
Run pnputil '/add-driver', (Join-Path $here 'pi5-mailbox\pi5mailbox.inf')
Run pnputil '/add-driver', (Join-Path $here 'vc7km\vc7km.inf')
Set-Content $count 0
$action = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Check"
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 10)
Register-ScheduledTask -TaskName $task -Action $action -Trigger (New-ScheduledTaskTrigger -AtStartup) -Settings $settings `
    -User SYSTEM -RunLevel Highest -Force | Out-Null
try {
    Run pnputil '/disable-device', $gpu
    Run pnputil '/add-driver', (Join-Path $here 'pi5-mailbox\pi5mailbox.inf'), '/install'
    Run pnputil '/add-driver', (Join-Path $here 'vc7km\vc7km.inf'), '/install'
} catch { Say "$_"; Undo; throw }
Say "installed: service $(Service). Restart Windows to finish."
