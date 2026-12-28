<#  Switches a Raspberry Pi 5 running Windows from rpi5-uefi to RasPutWin's graphics driver.
    Nothing else is replaced except the mailbox driver, which gains one request.
      -Prepare  step 1: mailbox driver and the GPU interrupt helper. Then restart.
      -Install  step 2: the graphics driver itself
      -Keep     stop the start-up check that would undo it automatically
      -Remove   go back to the previous graphics driver. Then restart.
      -Check    used by the start-up task
    "previous" must hold a signed, already trusted copy of the current graphics driver.  #>
param([switch]$Prepare, [switch]$Install, [switch]$Keep, [switch]$Remove, [switch]$Check)
$ErrorActionPreference = 'Stop'
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') { throw 'Run this on the Raspberry Pi 5.' }
$me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (!$me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run this as administrator.' }
$here = $PSScriptRoot
$log = Join-Path $here 'graphics-log.txt'
$task = 'Pi5GraphicsCheck'
$display = 'ACPI\RPI1001\0'
$gpu = 'ACPI\RPI1000\0'
$trip = 'HKLM:\SYSTEM\CurrentControlSet\Services\pi5vc7guard\Parameters'
$saved = Join-Path $here 'store-copy'
# An earlier version of this script turned the old GPU driver off this way.
$helper = 'HKLM:\SYSTEM\CurrentControlSet\Services\Pi5V3d'
$helperStart = Join-Path $here 'pi5v3d-start.txt'
function Say($text) { $line = "$(Get-Date -Format s) $text"; Add-Content $log $line; Write-Host $line }
function Run([string[]]$arguments) {
    $o = & pnputil @arguments; $code = $LASTEXITCODE
    Say "pnputil $($arguments -join ' ') -> $code"
    if ($code -notin 0, 259, 3010) { Say ($o -join ' | '); throw "pnputil failed ($code)" }
}
function Prop($name) { (Get-PnpDeviceProperty -InstanceId $display -KeyName $name -ErrorAction SilentlyContinue).Data }
function State { "service $(Prop DEVPKEY_Device_Service), problem $([int](Prop DEVPKEY_Device_ProblemCode))" }
function Working { (Prop DEVPKEY_Device_Service) -eq 'vc7km' -and [int](Prop DEVPKEY_Device_ProblemCode) -eq 0 }
function Trip([uint32]$value) {
    if (!(Test-Path $trip)) { New-Item $trip -Force | Out-Null }
    Set-ItemProperty $trip Trip ([BitConverter]::ToInt32([BitConverter]::GetBytes($value), 0)) -Type DWord
}
function OldStore { Get-ChildItem C:\Windows\System32\DriverStore\FileRepository -Directory -Filter 'pi5graphics.inf_arm64_*' | Select-Object -First 1 }
function Undo {
    Say "Going back to the previous graphics driver ($(State))"
    Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
    if (Test-Path $helperStart) {
        Set-ItemProperty $helper Start ([int](Get-Content $helperStart)) -Type DWord
        Say "GPU helper start type back to $(Get-Content $helperStart)"
    }
    if (!(OldStore)) { $null = & pnputil /add-driver (Join-Path $here 'previous\pi5graphics.inf'); Say "previous package -> $LASTEXITCODE" }
    foreach ($d in Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -in 'vc7km.inf', 'pi5vc7gpu.inf' }) {
        $null = & pnputil /delete-driver $d.Driver /uninstall /force
        Say "removed $($d.Driver) -> $LASTEXITCODE"
    }
    $null = & pnputil /scan-devices
    Say "now: $(State)"
}

if ($Check) {
    Start-Sleep -Seconds 90
    Say "start check: $(State)"
    if (!(Working)) {
        # It may only have started before the GPU helper was ready.
        $null = & pnputil /restart-device $display; Say "restart display -> $LASTEXITCODE"
        Start-Sleep -Seconds 30
        Say "second check: $(State)"
    }
    if (Working) { Trip 0; return }
    Undo; & shutdown /r /t 5; return
}
if ($Keep) { Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue; Trip 0x80000000; Say 'kept'; return }
if ($Remove) { Undo; Say 'Restart Windows to finish.'; return }

if ($Prepare) {
    foreach ($f in 'vc7km\vc7km.inf', 'pi5vc7gpu\pi5vc7gpu.inf', 'pi5-mailbox\pi5mailbox.inf', 'previous\pi5graphics.inf') {
        if (!(Test-Path (Join-Path $here $f))) { throw "Missing $f" }
    }
    foreach ($id in $display, $gpu) { $null = Get-PnpDevice -InstanceId $id }
    # A check left from an earlier attempt would undo this at the next start.
    Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
    New-Item $saved -ItemType Directory -Force | Out-Null
    Get-ChildItem (OldStore).FullName -File | Where-Object Extension -in '.sys', '.dll', '.inf', '.cat' | Copy-Item -Destination $saved
    foreach ($cer in Get-ChildItem $here -Filter *.cer) {
        foreach ($store in 'Root', 'TrustedPublisher') { $null = Import-Certificate $cer.FullName -CertStoreLocation "Cert:\LocalMachine\$store" }
        Say "trusted $($cer.Name)"
    }
    # Everything is staged first, so a bad package stops here with nothing changed.
    Run '/add-driver', (Join-Path $here 'pi5-mailbox\pi5mailbox.inf')
    Run '/add-driver', (Join-Path $here 'vc7km\vc7km.inf')
    Run '/add-driver', (Join-Path $here 'pi5-mailbox\pi5mailbox.inf'), '/install'
    Run '/add-driver', (Join-Path $here 'pi5vc7gpu\pi5vc7gpu.inf'), '/install'
    Say 'Restart Windows, then run this again with -Install.'
    return
}
if ($Install) {
    # Both helpers must be running before the driver starts.
    if ((Get-PnpDeviceProperty -InstanceId $gpu -KeyName DEVPKEY_Device_Service).Data -ne 'pi5vc7gpu' -or (Get-PnpDevice -InstanceId $gpu).Status -ne 'OK') { throw 'Run -Prepare and restart first.' }
    $mailbox = [version](Get-PnpDeviceProperty -InstanceId 'ACPI\RPI1012\0' -KeyName DEVPKEY_Device_DriverVersion).Data
    if ($mailbox -lt [version]'0.1.0.17' -or (Get-PnpDevice -InstanceId 'ACPI\RPI1012\0').Status -ne 'OK') { throw 'The new mailbox driver is not running.' }
    Trip 0
    $action = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Check"
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 10)
    $null = Register-ScheduledTask -TaskName $task -Action $action -Trigger (New-ScheduledTaskTrigger -AtStartup) -Settings $settings -User SYSTEM -RunLevel Highest -Force
    Say "before: $(State)"
    Run '/add-driver', (Join-Path $here 'vc7km\vc7km.inf'), '/install'
    Start-Sleep -Seconds 5
    Say "after: $(State)"
    return
}
Write-Host 'Choose -Prepare, -Install, -Keep or -Remove.'
