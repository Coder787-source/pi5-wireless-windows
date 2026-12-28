# Swaps the Wi-Fi driver for RasPutWin's and goes back by itself if the network does not return.
# -Install starts the swap in the background (a remote session drops while Wi-Fi restarts),
# -Keep makes it stay, -Remove goes back now.
param([switch]$Install, [switch]$Swap, [switch]$Check, [switch]$Keep, [switch]$Remove)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$log = Join-Path $here 'wifi-log.txt'
$previous = Join-Path $here 'previous'
$swapTask = 'Pi5WifiSwap'
$checkTask = 'Pi5WifiCheck'
$ours = 'brcmfmac.inf', 'brcmfmac_sdio.inf'

function Say($text) { Add-Content $log "$(Get-Date -Format s) $text"; Write-Host $text }
function Adapter { Get-NetAdapter -ErrorAction SilentlyContinue | Where-Object InterfaceDescription -match 'CYW43455|RasPutWin|802\.11' | Select-Object -First 1 }
function Online {
    $a = Adapter
    if (!$a -or $a.Status -ne 'Up') { return $false }
    $gateway = (Get-NetRoute -InterfaceIndex $a.ifIndex -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue | Select-Object -First 1).NextHop
    [bool]($gateway -and (Test-Connection $gateway -Count 2 -Quiet))
}
function WaitOnline($seconds) {
    $end = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $end) { if (Online) { return $true }; Start-Sleep 5 }
    $false
}
function Task($name, $arguments, $trigger) {
    $action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" $arguments"
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $p = @{ TaskName = $name; Action = $action; Settings = $settings; User = 'SYSTEM'; RunLevel = 'Highest'; Force = $true }
    if ($trigger) { $p.Trigger = $trigger }
    Register-ScheduledTask @p | Out-Null
}
function DropTask($name) { Unregister-ScheduledTask -TaskName $name -Confirm:$false -ErrorAction SilentlyContinue }
function Packages($names) { Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -in $names } }
function RestoreProfiles {
    Start-Service WlanSvc -ErrorAction SilentlyContinue
    foreach ($f in Get-ChildItem (Join-Path $previous 'profiles') -Filter *.xml) {
        Say "profile: $((& netsh wlan add profile filename="$($f.FullName)" user=all) -join ' ')"
    }
}
function GoBack {
    Say 'Going back to the previous Wi-Fi driver'
    foreach ($d in Packages $ours) { $null = & pnputil /delete-driver $d.Driver /uninstall /force; Say "removed $($d.Driver) -> $LASTEXITCODE" }
    foreach ($inf in Get-ChildItem (Join-Path $previous 'driver') -Filter *.inf -Recurse) {
        $null = & pnputil /add-driver $inf.FullName /install; Say "restored $($inf.Name) -> $LASTEXITCODE"
    }
    $null = & pnputil /scan-devices
    Start-Sleep 20
    RestoreProfiles
    Say "online after going back: $(WaitOnline 120)"
    DropTask $checkTask
}

if ($Install) {
    if (!(Online)) { throw 'Wi-Fi must be working before the swap, so there is something to compare with and return to.' }
    $a = Adapter
    $inf = (Get-PnpDeviceProperty -InstanceId $a.PnPDeviceID -KeyName DEVPKEY_Device_DriverInfPath).Data
    if ($inf -notmatch '^oem\d+\.inf$') { throw "Unexpected current driver package: $inf" }
    if (Packages $ours) { throw 'RasPutWin Wi-Fi is already installed. Run -Remove first.' }
    Remove-Item $previous -Recurse -Force -ErrorAction SilentlyContinue
    New-Item "$previous\driver", "$previous\profiles" -ItemType Directory -Force | Out-Null
    $null = & pnputil /export-driver $inf "$previous\driver"
    if ($LASTEXITCODE) { throw 'Could not save the current driver.' }
    # Keys stay encrypted in these files; they only import on this computer.
    $null = & netsh wlan export profile folder="$previous\profiles"
    if (!(Get-ChildItem "$previous\profiles" -Filter *.xml)) { throw 'No saved Wi-Fi network found.' }
    Set-Content (Join-Path $previous 'inf.txt') $inf
    Set-Content (Join-Path $previous 'boots.txt') 0
    $trust = Join-Path $here 'pi5-rwwifi-test.cer'
    foreach ($store in 'Root', 'TrustedPublisher') { Import-Certificate -FilePath $trust -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null }
    foreach ($n in $ours) {
        $path = Join-Path $here "$($n -replace '\.inf$')\$n"
        $null = & pnputil /add-driver $path
        if ($LASTEXITCODE -notin 0, 259, 3010) { throw "Could not stage $n ($LASTEXITCODE)" }
    }
    Task $checkTask '-Check' (New-ScheduledTaskTrigger -AtStartup)
    Task $swapTask '-Swap' $null
    Start-ScheduledTask $swapTask
    Say 'Swap started in the background.'
}
elseif ($Swap) {
    try {
        Start-Sleep 5
        $old = Get-Content (Join-Path $previous 'inf.txt')
        $null = & pnputil /delete-driver $old /uninstall /force; Say "removed current $old -> $LASTEXITCODE"
        foreach ($n in $ours) {
            $null = & pnputil /add-driver (Join-Path $here "$($n -replace '\.inf$')\$n") /install; Say "installed $n -> $LASTEXITCODE"
        }
        $null = & pnputil /scan-devices
        Start-Sleep 30
        RestoreProfiles
        if (WaitOnline 180) { $a = Adapter; Say "online: $($a.InterfaceDescription) $($a.LinkSpeed)" }
        else {
            Say "not online. Adapter: $((Adapter).Status)"
            Get-PnpDevice -PresentOnly | Where-Object InstanceId -like 'SD\VID_02D0*' | ForEach-Object { Say "$($_.InstanceId) $($_.Status) $($_.Problem)" }
            GoBack
        }
    } catch { Say "swap failed: $_"; GoBack }
    finally { DropTask $swapTask }
}
elseif ($Check) {
    $count = Join-Path $previous 'boots.txt'
    $boots = 1 + [int](Get-Content $count)
    Set-Content $count $boots
    # Three starts without reaching the network (including crashes) means go back without waiting.
    if ($boots -lt 3 -and (WaitOnline 150)) { Set-Content $count 0; Say 'start check: online' }
    else { Say "start check failed (start $boots)"; GoBack; Restart-Computer -Force }
}
elseif ($Keep) { DropTask $checkTask; Say 'Keeping RasPutWin Wi-Fi.' }
elseif ($Remove) { Task $swapTask '-Check' $null; Set-Content (Join-Path $previous 'boots.txt') 9; Start-ScheduledTask $swapTask; Say 'Going back in the background (restarts Windows).' }
else { Get-Content $log -Tail 20; $a = Adapter; "adapter: $($a.InterfaceDescription) $($a.Status) $($a.LinkSpeed)" }
