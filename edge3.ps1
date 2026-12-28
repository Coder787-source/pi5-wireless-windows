$ProgressPreference='SilentlyContinue'
$m='C:\Pi5\mesa'; $u=(Get-CimInstance Win32_ComputerSystem).UserName
$i=[IO.File]::OpenRead("$m\pi5_dbg.exe.gz"); $g=New-Object IO.Compression.GZipStream($i,[IO.Compression.CompressionMode]::Decompress); $o=[IO.File]::Create("$m\pi5_dbg.exe"); $g.CopyTo($o); $o.Close(); $g.Close(); $i.Close()
$who=New-ScheduledTaskPrincipal -UserId $u -LogonType Interactive -RunLevel Limited
$e='C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe'; if(!(Test-Path $e)){ $e='C:\Program Files\Microsoft\Edge\Application\msedge.exe' }
function Mine { Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*C:\Pi5\mesa\edge-*' } }
foreach($t in @(@('nomsaa','--gpu-rasterization-msaa-sample-count=0'),@('plain',''))){
  Mine | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }; Start-Sleep 1
  $n="edge-$($t[0])"; $prof="$m\$n"; Remove-Item "$prof.log","$prof.dbg" -ErrorAction SilentlyContinue
  [IO.File]::WriteAllText("$m\$n.cmd","@echo off`r`nstart `"`" /min $m\pi5_dbg.exe $prof.dbg 16`r`nset PI5_MESA=1`r`nstart `"`" `"$e`" --user-data-dir=$prof --no-first-run --no-default-browser-check --disable-sync --ignore-gpu-blocklist --use-angle=d3d11 --disable-gpu-sandbox $($t[1]) --enable-logging --log-file=$prof.log --new-window file:///C:/Pi5/mesa/gl.html`r`n")
  Register-ScheduledTask -TaskName 'Pi5EdgeTest' -Action (New-ScheduledTaskAction -Execute 'cmd.exe' -Argument "/c $m\$n.cmd") -Principal $who -Force | Out-Null
  Start-ScheduledTask -TaskName 'Pi5EdgeTest'; Start-Sleep 17
  Unregister-ScheduledTask -TaskName 'Pi5EdgeTest' -Confirm:$false
  "=== $n"
  foreach($x in Mine | Where-Object { $_.CommandLine -match 'type=gpu-process' }){ $q=Get-Process -Id $x.ProcessId; "gpu process: mesa=$($q.Modules.ModuleName -contains 'pi5_d3d10.dll') args=$([regex]::Matches($x.CommandLine,'--(use-gl|use-angle|disable-gpu[a-z-]*)=?[a-z0-9-]*').Value -join ' ')" }
  Get-Content "$prof.log" | Where-Object { $_ -match 'ERROR|WARNING|FATAL' -and $_ -match 'gpu|angle|gl|viz|D3D|compos' -and $_ -notmatch 'oneauth|ReadPixels|CONSOLE' } | ForEach-Object { $l=$_ -replace '^\[[^\]]*?:(ERROR|WARNING|FATAL):','' -replace '-0x[0-9a-f]+',''; $l.Substring(0,[Math]::Min(230,$l.Length)) } | Group-Object | Sort-Object Count -Descending | Select-Object -First 9 | ForEach-Object { "$($_.Count)x $($_.Name)" }
  '-- mesa messages'
  Get-Content "$prof.dbg" -ErrorAction SilentlyContinue | ForEach-Object { $_ -replace '^\d+ ','' -replace 'allocation \w+','' } | Group-Object | Sort-Object Count -Descending | Select-Object -First 22 | ForEach-Object { "$($_.Count)x $($_.Name)" }
}
