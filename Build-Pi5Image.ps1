# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
Put Windows 11 ARM64 for a Raspberry Pi 5 on a USB-connected NVMe SSD, or in an image file.
.DESCRIPTION
Run in an elevated PowerShell on a Windows 11 PC, not on the Pi. You supply
Microsoft's Windows 11 ARM64 ISO.

With -SsdDrive the script ERASES the whole USB disk that holds that drive letter.
It refuses internal, boot and system disks, checks everything else first, and
erases only after you type the disk's name. Except for about 10 MB of temporary
files, it does not write to other drives.

With -Output it creates an image file and never writes to a physical disk.

Both add the patched firmware from this package and
damian5466's patched NVMe, Ethernet, fan and Bluetooth drivers.

The image has test signing on and automatic Windows updates off, because an
update can replace the patched NVMe driver and stop the Pi from booting.
.PARAMETER Iso
Path of the Windows 11 ARM64 ISO.
.PARAMETER SsdDrive
A drive letter on the USB-connected SSD to erase, such as D.
.PARAMETER Output
Path of the image to create. It must end in .img and must not exist.
.PARAMETER Edition
Edition name, such as "Windows 11 Pro". If omitted, the script asks.
.PARAMETER SizeGB
Image size. Windows extends C: to the whole SSD after setup.
.PARAMETER AllowAutomaticUpdates
Leave Windows Update at its normal settings.
.EXAMPLE
.\Build-Pi5Image.ps1 -Iso "$HOME\Downloads\Win11_Arm64.iso" -SsdDrive D
.EXAMPLE
.\Build-Pi5Image.ps1 -Iso D:\Win11_25H2_English_Arm64.iso -Output D:\pi5-windows.img -Edition "Windows 11 Pro"
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Iso,
    [Parameter(Mandatory, ParameterSetName = 'Ssd')][ValidatePattern('^[A-Za-z]:?\\?$')][string]$SsdDrive,
    [Parameter(Mandatory, ParameterSetName = 'Image')][string]$Output,
    [string]$Edition = '',
    [Parameter(ParameterSetName = 'Image')][ValidateRange(32, 256)][int]$SizeGB = 40,
    [switch]$AllowAutomaticUpdates
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Set-StrictMode -Version Latest

$downloads = @(
    @{ Name = 'drivers'
       Url = 'https://github.com/damian5466/rpi5-windows-drivers/releases/download/0.1a/RPi5-Windows-ARM64.zip'
       Sha256 = '6CEB2086F1605D23C17CCE836741271BF79C213FAA02F54FC9534C459E9C7CF0' },
    @{ Name = 'uefi'
       Url = 'https://github.com/damian5466/rpi5-uefi/releases/download/0.1a/RPi5-UEFI.zip'
       Sha256 = '1FCD00BE92F1F65318B441884FC74711B4CE450F5EA2690B5B11928862C394C2' }
)
# Only what a first boot, setup and Bluetooth need. The others can be added later.
$driverInfs = @(
    'nvme\pi5-stornvme.inf', 'rp1-service\pi5rp1.inf', 'rp1-clocks\pi5rp1clock.inf',
    'rp1-gpio\pi5gpio.inf', 'bcm2712-platform\pi5platform.inf', 'rp1-fan\pi5fan.inf',
    'rp1-ethernet\pi5ethernet.inf', 'bcm2712-gpio\pi5bcmgpio.inf',
    'bcm2712-uart\pi5bcmuart.inf', 'cyw-bluetooth\pi5bluetooth.inf'
)
$bootFiles = @('config.txt', 'bcm2712-rpi-5-b.dtb', 'overlays', 'RPI_NV0.bin', 'RPI_NV1.bin', 'licenses')

function Step([string]$Text) { Write-Host "`n== $Text" -ForegroundColor Cyan }
function Invoke-Tool([string]$What, [string]$File, [string[]]$Arguments) {
    $text = & $File @Arguments 2>&1 | Out-String
    if ($LASTEXITCODE) { throw "$What failed (exit $LASTEXITCODE):`n$text" }
    return $text
}
# A certificate as Windows keeps it in the registry: SHA-1 property, then the certificate.
function Get-CertificateBlob([Security.Cryptography.X509Certificates.X509Certificate2]$Certificate) {
    $blob = [Collections.Generic.List[byte]]::new()
    foreach ($entry in @(@(3, $Certificate.GetCertHash()), @(32, $Certificate.RawData))) {
        foreach ($number in $entry[0], 1, $entry[1].Length) { $blob.AddRange([BitConverter]::GetBytes([uint32]$number)) }
        $blob.AddRange([byte[]]$entry[1])
    }
    return ($blob | ForEach-Object { $_.ToString('X2') }) -join ''
}
# A fixed VHD is a raw disk image followed by a 512-byte footer.
function Remove-VhdFooter([string]$Path, [long]$ExpectedSize) {
    $stream = [IO.File]::Open($Path, 'Open', 'ReadWrite', 'None')
    try {
        if ($stream.Length -ne $ExpectedSize + 512) { throw "Unexpected VHD size: $($stream.Length)" }
        $footer = New-Object byte[] 8
        [void]$stream.Seek($ExpectedSize, 'Begin')
        [void]$stream.Read($footer, 0, 8)
        if ([Text.Encoding]::ASCII.GetString($footer) -ne 'conectix') { throw 'VHD footer not found.' }
        $stream.SetLength($ExpectedSize)
    } finally { $stream.Dispose() }
}

# Return the reason a disk must not be erased, or nothing if it is acceptable.
function Get-DiskRefusal($Disk, [char[]]$Letters, [char[]]$ProtectedLetters) {
    if ($null -eq $Disk -or @($Disk).Count -ne 1) { return 'the drive letter does not belong to exactly one disk' }
    if ("$($Disk.BusType)" -ne 'USB') { return "it is connected by $($Disk.BusType), not USB" }
    if ($Disk.IsBoot -or $Disk.IsSystem) { return 'Windows on this PC uses it' }
    foreach ($letter in $Letters) { if ($letter -in $ProtectedLetters) { return "it holds drive ${letter}:, which this script needs" } }
    if ($Disk.IsReadOnly -or $Disk.IsOffline) { return 'it is read-only or offline' }
    if ($Disk.Size -lt 60GB) { return 'it is smaller than 60 GB' }
    if ($Disk.LogicalSectorSize -ne 512) { return 'its USB adapter uses 4096-byte sectors, so the Pi could not read the result' }
}

$identity = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (!$identity.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run this in an elevated PowerShell.' }
if ([Environment]::OSVersion.Version.Build -lt 22000) { Write-Warning 'Windows 11 is recommended for building this image; an older DISM may refuse the ISO.' }

$Iso = (Resolve-Path -LiteralPath $Iso).ProviderPath
$toSsd = $PSCmdlet.ParameterSetName -eq 'Ssd'
$vhd = ''
if ($toSsd) {
    $letter = [char]::ToUpperInvariant($SsdDrive[0])
    $disk = Get-Partition -DriveLetter $letter | Get-Disk
    $letters = @($disk | Get-Partition | Where-Object DriveLetter | ForEach-Object { [char]::ToUpperInvariant($_.DriveLetter) })
    $protected = @($env:SystemDrive, $Iso, $PSScriptRoot, $env:TEMP | ForEach-Object { [char]::ToUpperInvariant($_[0]) }) + 'C'
    $refusal = Get-DiskRefusal $disk $letters $protected
    if ($refusal) { throw "Refusing to erase the disk with drive ${letter}: because $refusal." }
    $ssdId = $disk.UniqueId; $ssdSize = $disk.Size; $ssdName = "$($disk.FriendlyName)".Trim()
} else {
    $Output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
    if ([IO.Path]::GetExtension($Output) -ne '.img') { throw '-Output must end in .img' }
    $vhd = [IO.Path]::ChangeExtension($Output, '.building.vhd')
    foreach ($path in $Output, $vhd) { if (Test-Path -LiteralPath $path) { throw "Already exists: $path" } }
}
$firmware = Join-Path $PSScriptRoot 'firmware\RPI_EFI.fd'
$expected = ((Get-Content -LiteralPath "$firmware.sha256" -Raw) -split '\s+')[0]
if ((Get-FileHash -LiteralPath $firmware -Algorithm SHA256).Hash -ne $expected) { throw 'firmware\RPI_EFI.fd is damaged. Extract the package again.' }

if (!$toSsd) {
    $sizeBytes = [long]$SizeGB * 1GB
    $drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($Output))
    if ($drive.DriveFormat -ne 'NTFS') { throw "Put the image on an NTFS drive; $($drive.Name) is $($drive.DriveFormat)." }
    if ($drive.AvailableFreeSpace -lt $sizeBytes + 5GB) { throw "$($drive.Name) needs $($SizeGB + 5) GB free." }
}

$work = Join-Path $env:TEMP ('pi5-image-' + [Guid]::NewGuid().ToString('N'))
New-Item $work -ItemType Directory | Out-Null
$isoMounted = $false; $vhdMounted = $false; $done = $false; $hives = @()
try {
    Step 'Downloading and checking damian5466''s release 0.1a'
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    foreach ($item in $downloads) {
        $zip = Join-Path $work "$($item.Name).zip"
        Invoke-WebRequest -Uri $item.Url -OutFile $zip -UseBasicParsing
        if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $item.Sha256) { throw "Checksum mismatch: $($item.Url)" }
        Expand-Archive -LiteralPath $zip -DestinationPath (Join-Path $work $item.Name)
    }
    $drivers = Join-Path $work 'drivers'
    $uefi = Join-Path $work 'uefi'
    foreach ($inf in $driverInfs) { if (!(Test-Path -LiteralPath (Join-Path $drivers $inf))) { throw "Missing driver: $inf" } }
    foreach ($file in $bootFiles) { if (!(Test-Path -LiteralPath (Join-Path $uefi $file))) { throw "Missing boot file: $file" } }

    Step 'Reading the Windows ISO'
    $isoImage = Mount-DiskImage -ImagePath $Iso -Access ReadOnly -PassThru
    $isoMounted = $true
    $isoLetter = ($isoImage | Get-Volume).DriveLetter
    $wim = 'install.wim', 'install.esd' | ForEach-Object { "${isoLetter}:\sources\$_" } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (!$wim) { throw 'This ISO has no sources\install.wim or install.esd.' }
    $editions = @(Get-WindowsImage -ImagePath $wim)
    if ($Edition) { $choice = $editions | Where-Object ImageName -eq $Edition | Select-Object -First 1 }
    else {
        $editions | ForEach-Object { Write-Host ('{0,3}  {1}' -f $_.ImageIndex, $_.ImageName) }
        $answer = Read-Host 'Number of the edition you have a license for'
        $choice = $editions | Where-Object { "$($_.ImageIndex)" -eq $answer.Trim() } | Select-Object -First 1
    }
    if (!$choice) { throw "Edition not found. Available: $(($editions | ForEach-Object ImageName) -join ', ')" }
    $info = Get-WindowsImage -ImagePath $wim -Index $choice.ImageIndex
    if ("$($info.Architecture)" -notin '12', 'ARM64') { throw 'This is not an ARM64 ISO. Download "Windows 11 for Arm-based PCs".' }
    $build = ([version]$info.Version).Build
    if ($build -lt 26100) { throw "Windows build $build is too old. Use Windows 11 24H2, 25H2 or 26H2." }
    if ($build -notin 26100, 26200, 26300) { Write-Warning "The NVMe driver is from the 26100 family (24H2, 25H2 and 26H2); this ISO is $build. It may not boot." }
    Write-Host "$($info.ImageName), version $($info.Version)"

    $oldConfig = @()
    if ($toSsd) {
        Step "Everything below will be ERASED from $ssdName"
        $disk | Format-List Number, FriendlyName, BusType, @{ n = 'SizeGB'; e = { [math]::Round($_.Size / 1GB) } } | Out-Host
        $disk | Get-Partition | Format-Table PartitionNumber, DriveLetter, Type, @{ n = 'SizeGB'; e = { [math]::Round($_.Size / 1GB, 1) } } | Out-Host
        Write-Host 'This cannot be undone. Your other drives are not changed.' -ForegroundColor Yellow
        if ((Read-Host "To erase it, type: ERASE $ssdName") -cne "ERASE $ssdName") { throw 'Cancelled. Nothing was erased.' }
        if (Test-Path -LiteralPath "${letter}:\config.txt") { $oldConfig = @(Get-Content -LiteralPath "${letter}:\config.txt") }
        # The disk may have been swapped while the prompt was open: check it again.
        $disk = Get-Partition -DriveLetter $letter | Get-Disk
        $refusal = Get-DiskRefusal $disk $letters $protected
        if ($refusal -or $disk.UniqueId -ne $ssdId -or $disk.Size -ne $ssdSize) { throw 'The disk changed. Nothing was erased.' }
        $script = Join-Path $work 'diskpart.txt'
        Set-Content -LiteralPath $script -Encoding Ascii -Value "select disk $($disk.Number)", 'clean'
        Invoke-Tool 'Erasing the SSD' 'diskpart.exe' @('/s', $script) | Out-Null
        Update-HostStorageCache
        $disk = Get-Disk -Number $disk.Number
        if ($disk.UniqueId -ne $ssdId) { throw 'The disk number changed after erasing. Stopped.' }
    } else {
        Step "Creating a $SizeGB GB image (this writes the whole file)"
        $script = Join-Path $work 'diskpart.txt'
        Set-Content -LiteralPath $script -Encoding Ascii -Value "create vdisk file=`"$vhd`" maximum=$($SizeGB * 1024) type=fixed"
        Invoke-Tool 'Creating the image' 'diskpart.exe' @('/s', $script) | Out-Null
        if (!(Test-Path -LiteralPath $vhd)) { throw 'diskpart did not create the image.' }
        Mount-DiskImage -ImagePath $vhd -StorageType VHD -NoDriveLetter | Out-Null
        $vhdMounted = $true
        $disk = Get-DiskImage -ImagePath $vhd | Get-Disk
        # Prove this is the new, empty virtual disk before anything formats it.
        if (@($disk).Count -ne 1 -or "$($disk.BusType)" -ne 'File Backed Virtual' -or $disk.Size -ne $sizeBytes -or
            "$($disk.PartitionStyle)" -ne 'RAW' -or $disk.IsBoot -or $disk.IsSystem) { throw 'Safety check failed: the mounted disk is not the new image.' }
        if ($disk.LogicalSectorSize -ne 512) { throw 'Unexpected sector size.' }
    }

    $used = @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name[0] })
    $free = @([char[]]'STUVWXYZPQRMNO' | Where-Object { $_ -notin $used } | Select-Object -First 2)
    if ($free.Count -lt 2) { throw 'Two free drive letters are needed.' }
    $boot = "$($free[0]):"; $windows = "$($free[1]):"
    Set-Content -LiteralPath $script -Encoding Ascii -Value @(
        "select disk $($disk.Number)", 'convert gpt',
        'create partition efi size=1024', 'format quick fs=fat32 label="PI5BOOT"', "assign letter=$($free[0])",
        'create partition msr size=16',
        'create partition primary', 'format quick fs=ntfs label="Windows"', "assign letter=$($free[1])"
    )
    Invoke-Tool 'Partitioning the image' 'diskpart.exe' @('/s', $script) | Out-Null
    foreach ($letter in $boot, $windows) { if (!(Test-Path "$letter\")) { throw "Volume $letter was not created." } }

    # Keep DISM's working files and log on the target instead of the PC's own drive.
    $dismWork = "$windows\Pi5Build"
    New-Item $dismWork -ItemType Directory | Out-Null
    $dism = @{ ScratchDirectory = $dismWork; LogPath = "$dismWork\dism.log" }

    Step 'Copying Windows (this is the long step)'
    Expand-WindowsImage -ImagePath $wim -Index $choice.ImageIndex -ApplyPath "$windows\" @dism | Out-Null

    Step 'Adding drivers'
    foreach ($inf in $driverInfs) {
        Add-WindowsDriver -Path "$windows\" -Driver (Join-Path $drivers $inf) -ForceUnsigned @dism | Out-Null
        Write-Host "  $inf"
    }
    # Setup needs the patched NVMe driver before it installs any device, so also
    # put it in place of the original, which is kept as stornvme.sys.orig.
    $patched = Join-Path $drivers 'nvme\stornvme.sys'
    $target = "$windows\Windows\System32\drivers\stornvme.sys"
    $patchedHash = (Get-FileHash -LiteralPath $patched -Algorithm SHA256).Hash
    if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne $patchedHash) {
        Invoke-Tool 'takeown' 'takeown.exe' @('/f', $target) | Out-Null
        Invoke-Tool 'icacls' 'icacls.exe' @($target, '/grant', '*S-1-5-32-544:F') | Out-Null
        Move-Item -LiteralPath $target -Destination "$target.orig"
        Copy-Item -LiteralPath $patched -Destination $target
    }
    if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne $patchedHash) { throw 'The patched NVMe driver is not in place.' }

    Step 'Setting up boot files'
    Invoke-Tool 'bcdboot' 'bcdboot.exe' @("$windows\Windows", '/s', $boot, '/f', 'UEFI') | Out-Null
    if (!(Test-Path -LiteralPath "$boot\EFI\Boot\bootaa64.efi")) { throw 'The ARM64 boot loader was not created.' }
    Invoke-Tool 'bcdedit' 'bcdedit.exe' @('/store', "$boot\EFI\Microsoft\Boot\BCD", '/set', '{default}', 'testsigning', 'on') | Out-Null
    foreach ($file in $bootFiles) { Copy-Item -LiteralPath (Join-Path $uefi $file) -Destination "$boot\" -Recurse }
    Copy-Item -LiteralPath $firmware -Destination "$boot\RPI_EFI.fd"
    if ((Get-FileHash -LiteralPath "$boot\RPI_EFI.fd" -Algorithm SHA256).Hash -ne $expected) { throw 'The firmware was not written correctly.' }
    if ($oldConfig) {
        # Keep the previous file for reference, and its overclock ready to enable.
        Set-Content -LiteralPath "$boot\raspios-config.txt" -Value $oldConfig -Encoding Ascii
        $clocks = @($oldConfig | Where-Object { $_ -match '^\s*(arm_freq|gpu_freq|v3d_freq|core_freq|over_voltage\w*)\s*=' } | ForEach-Object { '#' + $_.Trim() })
        if ($clocks) {
            Add-Content -LiteralPath "$boot\config.txt" -Encoding Ascii -Value (@('', '# Your previous overclock. Remove the # signs once Windows starts reliably.') + $clocks)
        }
    }

    Step 'Applying Windows settings'
    $certificate = [Security.Cryptography.X509Certificates.X509Certificate2]::new((Join-Path $drivers 'RPi5-test.cer'))
    $blob = Get-CertificateBlob $certificate
    Invoke-Tool 'Loading SOFTWARE' 'reg.exe' @('load', 'HKLM\PI5SW', "$windows\Windows\System32\config\SOFTWARE") | Out-Null
    $hives += 'HKLM\PI5SW'
    foreach ($store in 'ROOT', 'TrustedPublisher') {
        Invoke-Tool 'Trusting the driver certificate' 'reg.exe' @('add',
            "HKLM\PI5SW\Microsoft\SystemCertificates\$store\Certificates\$($certificate.Thumbprint)",
            '/v', 'Blob', '/t', 'REG_BINARY', '/d', $blob, '/f') | Out-Null
    }
    if (!$AllowAutomaticUpdates) {
        Invoke-Tool 'Update policy' 'reg.exe' @('add', 'HKLM\PI5SW\Policies\Microsoft\Windows\WindowsUpdate\AU',
            '/v', 'NoAutoUpdate', '/t', 'REG_DWORD', '/d', '1', '/f') | Out-Null
    }
    Invoke-Tool 'Loading SYSTEM' 'reg.exe' @('load', 'HKLM\PI5SYS', "$windows\Windows\System32\config\SYSTEM") | Out-Null
    $hives += 'HKLM\PI5SYS'
    # Fast Startup would keep the Wi-Fi chip powered across a shutdown.
    Invoke-Tool 'Fast Startup' 'reg.exe' @('add', 'HKLM\PI5SYS\ControlSet001\Control\Session Manager\Power',
        '/v', 'HiberbootEnabled', '/t', 'REG_DWORD', '/d', '0', '/f') | Out-Null

    # Let Windows start from USB, and wait up to 30 seconds for a slow boot drive.
    Invoke-Tool 'USB boot' 'reg.exe' @('add', 'HKLM\PI5SYS\ControlSet001\Control',
        '/v', 'BootDriverFlags', '/t', 'REG_DWORD', '/d', '0x1c', '/f') | Out-Null
    Invoke-Tool 'Boot drive wait' 'reg.exe' @('add', 'HKLM\PI5SYS\ControlSet001\Control\PnP',
        '/v', 'PollBootPartitionTimeout', '/t', 'REG_DWORD', '/d', '30000', '/f') | Out-Null

    # Windows runs SetupComplete.cmd once, at the end of setup.
    $scripts = "$windows\Windows\Setup\Scripts"
    New-Item $scripts -ItemType Directory -Force | Out-Null
    Set-Content -LiteralPath "$scripts\SetupComplete.cmd" -Encoding Ascii -Value @(
        '@echo off',
        'powershell -NoProfile -ExecutionPolicy Bypass -Command "Update-HostStorageCache; $m=(Get-PartitionSupportedSize -DriveLetter C).SizeMax; Resize-Partition -DriveLetter C -Size $m" > "%SystemRoot%\Temp\pi5-extend.log" 2>&1'
    )
    New-Item "$windows\Pi5" -ItemType Directory | Out-Null
    foreach ($name in 'damian', 'wifi', 'firmware', 'Install.ps1', 'README.md') {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination "$windows\Pi5\" -Recurse
    }
    Remove-Item -LiteralPath $dismWork -Recurse -Force -ErrorAction SilentlyContinue
    $done = $true
} finally {
    foreach ($hive in $hives) {
        reg.exe unload $hive 2>&1 | Out-Null
        if ($LASTEXITCODE) { $done = $false; Write-Warning "Could not unload $hive. Run: reg unload $hive" }
    }
    if ($vhdMounted) { Dismount-DiskImage -ImagePath $vhd | Out-Null }
    if ($isoMounted) { Dismount-DiskImage -ImagePath $Iso | Out-Null }
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
    if (!$done -and $vhd -and (Test-Path -LiteralPath $vhd)) { Remove-Item -LiteralPath $vhd -Force -ErrorAction SilentlyContinue }
}
if (!$done) { throw 'Windows was not finished.' }

Step 'Finishing'
if ($toSsd) {
    # The EFI partition cannot be found by letter, so safe removal flushes that one.
    Write-VolumeCache -DriveLetter $free[1]
    Write-Host "Done. Use Safely Remove Hardware for $ssdName, then put it in the Pi."
    return
}
Remove-VhdFooter $vhd $sizeBytes
Move-Item -LiteralPath $vhd -Destination $Output
Write-Host "Done: $Output"
Write-Host 'Flash it to the SSD with Raspberry Pi Imager ("Use custom"). Flashing erases the SSD.'
