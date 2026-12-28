$ProgressPreference='SilentlyContinue'; $ErrorActionPreference='Continue'
$inst={
<#
Adds Mesa's Direct3D 10.1 driver beside the installed Pi 5 graphics driver.
Programs keep the normal driver unless they are started with PI5_MESA=1.

  Install-Mesa.ps1            install from this folder (pi5_d3d10.dll, Pi5D3D.dll)
  Install-Mesa.ps1 -Remove    put the normal driver back and turn the interface off

Run as administrator, then restart. EXPERIMENTAL: while this is installed, any
program on the PC can send unchecked commands to the GPU.
#>
param([string]$From = $PSScriptRoot, [switch]$Remove)
$ErrorActionPreference = 'Stop'
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators')
if (-not $admin) { throw 'Run this as administrator.' }

# The folder Windows loads the graphics driver from.
$class = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
$umd = Get-ChildItem $class -ErrorAction SilentlyContinue |
    ForEach-Object { (Get-ItemProperty $_.PSPath -Name UserModeDriverName -ErrorAction SilentlyContinue).UserModeDriverName } |
    Where-Object { $_ -match '\\Pi5D3D\.dll$' } | Select-Object -First 1
if (-not $umd) { throw 'The Pi 5 graphics driver is not installed.' }
$dir = Split-Path $umd
$service = 'HKLM:\SYSTEM\CurrentControlSet\Services\Pi5Graphics'
$hash = { param($p) (Get-FileHash $p).Hash }

# Driver files belong to TrustedInstaller; let administrators change this folder.
& takeown.exe /f $dir | Out-Null
& icacls.exe $dir /grant '*S-1-5-32-544:F' | Out-Null
function Replace-File([string]$Source, [string]$Name) {
    $target = Join-Path $dir $Name
    if (Test-Path $target) {
        if ((& $hash $target) -eq (& $hash $Source)) { "$Name is already up to date"; return }
        & takeown.exe /f $target | Out-Null
        & icacls.exe $target /grant '*S-1-5-32-544:F' | Out-Null
        # A file in use can be renamed but not overwritten.
        $old = "$Name.$(Get-Date -Format yyyyMMddHHmmss).old"
        Rename-Item $target $old
        try { Copy-Item $Source $target } catch { Rename-Item (Join-Path $dir $old) $Name; throw }
    } else { Copy-Item $Source $target }
    "$Name updated"
}

$base = Join-Path $dir 'Pi5D3D-base.dll'
if ($Remove) {
    if (Test-Path $base) { Replace-File $base 'Pi5D3D.dll' }
    Remove-ItemProperty $service -Name MesaEscape -ErrorAction SilentlyContinue
    'Removed. Restart to finish.'
    return
}
foreach ($file in 'pi5_d3d10.dll', 'Pi5D3D.dll') {
    if (-not (Test-Path (Join-Path $From $file))) { throw "$file is missing from $From." }
}
# Keep the normal driver under a second name. Never save the switch over it.
$switch = Join-Path $From 'Pi5D3D.dll'
if ((Get-Item $switch).Length -gt 200KB) { throw "Pi5D3D.dll in $From is the driver itself, not the switch." }
if (-not (Test-Path $base)) {
    if ((Get-Item $umd).Length -lt 200KB) { throw 'The normal driver is missing; reinstall the graphics driver first.' }
    Copy-Item $umd $base
}
Replace-File (Join-Path $From 'pi5_d3d10.dll') 'pi5_d3d10.dll'
Replace-File $switch 'Pi5D3D.dll'
Set-ItemProperty $service -Name MesaEscape -Value 1 -Type DWord
Get-ChildItem $dir -Filter '*.dll.*.old' | Remove-Item -Force -ErrorAction SilentlyContinue
'Installed. Restart to finish, then use Edge-Mesa.cmd to try it.'

}
function T($what){ $env:PI5_MESA=$null; $m='C:\Pi5\mesa'; $p=Start-Process "$m\pi5_d3d.exe" -WorkingDirectory $m -RedirectStandardOutput "$m\d3d.txt" -RedirectStandardError "$m\d3d.err" -PassThru -WindowStyle Hidden; $null=$p.Handle; if(!$p.WaitForExit(30000)){ $p.Kill(); 'TIMED OUT' }; "[$what] " + ((Get-Content "$m\d3d.txt" | Where-Object { $_ -match 'mesa driver|PASS|FAIL' }) -join ' | ') }
'--- install'; & $inst -From C:\Pi5\mesa; T 'installed'
'--- remove'; & $inst -Remove; T 'removed'
"flag after remove: $((Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\Pi5Graphics).MesaEscape)"
'--- install again'; & $inst -From C:\Pi5\mesa; T 'installed again'
"flag: $((Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\Pi5Graphics).MesaEscape)"
Get-ChildItem C:\Windows\System32\DriverStore\FileRepository\pi5graphics.inf_arm64_ebc1ba54a6ebdec0 | ForEach-Object { "$($_.Name) $($_.Length)" }
