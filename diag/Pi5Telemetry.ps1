# Publishes Raspberry Pi 5 sensor readings as Performance Monitor counters ("Pi5 Hardware").
$cat = 'Pi5 Hardware'
$names = 'SoC Temperature (C)', 'SoC Temperature (tenths of C)', 'Fan Speed (RPM)', 'Fan Duty (%)'
if (-not [Diagnostics.PerformanceCounterCategory]::Exists($cat)) {
    $c = New-Object Diagnostics.CounterCreationDataCollection
    foreach ($n in $names) {
        [void]$c.Add((New-Object Diagnostics.CounterCreationData($n, $n, [Diagnostics.PerformanceCounterType]::NumberOfItems32)))
    }
    [void][Diagnostics.PerformanceCounterCategory]::Create($cat, 'Raspberry Pi 5 hardware sensors',
        [Diagnostics.PerformanceCounterCategoryType]::SingleInstance, $c)
}
$pc = @{}
foreach ($n in $names) { $pc[$n] = New-Object Diagnostics.PerformanceCounter($cat, $n, $false) }
$fan = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\RPI0008\1\Device Parameters'
while ($true) {
    try {
        $z = Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction Stop | Select-Object -First 1
        $tenths = [int][Math]::Round($z.CurrentTemperature - 2731.5)
        $pc['SoC Temperature (tenths of C)'].RawValue = $tenths
        $pc['SoC Temperature (C)'].RawValue = [int][Math]::Round($tenths / 10.0)
    } catch { }
    try {
        $f = Get-ItemProperty $fan -ErrorAction Stop
        $pc['Fan Speed (RPM)'].RawValue = [int]$f.DiagRpm
        if ($f.DiagRange -gt 0) { $pc['Fan Duty (%)'].RawValue = [int][Math]::Round(100.0 * $f.DiagDuty / $f.DiagRange) }
    } catch { }
    Start-Sleep -Seconds 2
}
