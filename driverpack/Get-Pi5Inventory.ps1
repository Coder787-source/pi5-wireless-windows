# Lists the Raspberry Pi hardware blocks the firmware exposes (ACPI RPI* IDs), the driver bound to each and its status.
# Useful for checking a Pi 500 or CM5: run it and compare against a Pi 5.
$model = (Get-CimInstance Win32_ComputerSystem).Model
$bios = (Get-CimInstance Win32_BIOS).SMBIOSBIOSVersion
"Board: $model   Firmware: $bios"
Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like 'ACPI\RPI*' } | Sort-Object InstanceId | ForEach-Object {
    $drv = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_DriverInfPath -ErrorAction SilentlyContinue).Data
    $prob = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -ErrorAction SilentlyContinue).Data
    [pscustomobject]@{ Id = $_.InstanceId; Name = $_.FriendlyName; Driver = $drv; Problem = $prob }
} | Format-Table -AutoSize -Wrap
