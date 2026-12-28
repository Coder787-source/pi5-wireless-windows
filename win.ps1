$ProgressPreference='SilentlyContinue'
$m='C:\Pi5\mesa'; $u=(Get-CimInstance Win32_ComputerSystem).UserName
"signed in: $([bool]$u), desktop running: $([bool](Get-Process explorer -ErrorAction SilentlyContinue))"
if(!$u -or !(Get-Process explorer -ErrorAction SilentlyContinue)){ 'NOT SIGNED IN'; return }
$who=New-ScheduledTaskPrincipal -UserId $u -LogonType Interactive -RunLevel Limited
function InSession($cmd,$file,$text,$sec){
  Remove-Item $file -ErrorAction SilentlyContinue
  Register-ScheduledTask -TaskName 'Pi5EdgeTest' -Action (New-ScheduledTaskAction -Execute 'cmd.exe' -Argument "/c $cmd") -Principal $who -Force | Out-Null
  Start-ScheduledTask -TaskName 'Pi5EdgeTest'
  for($i=0;$i -lt $sec;$i++){ Start-Sleep 1; if((Test-Path $file) -and (Select-String -Path $file -Pattern $text -Quiet)){ Start-Sleep 1; break } }
  Unregister-ScheduledTask -TaskName 'Pi5EdgeTest' -Confirm:$false
}
foreach($t in 'blt','flip'){ foreach($drv in 'mesa','base'){
  "=== window $t, $drv driver"
  InSession "$m\pi5_share.exe window $t $drv > $m\w-$t-$drv.txt 2>&1" "$m\w-$t-$drv.txt" 'PASS|FAIL|CRASH' 40
  Get-Content "$m\w-$t-$drv.txt" -Tail 16
} }
$e='C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe'; if(!(Test-Path $e)){ $e='C:\Program Files\Microsoft\Edge\Application\msedge.exe' }
$prof="$m\edge-full"; Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*C:\Pi5\mesa\edge-*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
[IO.File]::WriteAllText("$m\edge-full.cmd","@echo off`r`nset PI5_MESA=1`r`nstart `"`" `"$e`" --user-data-dir=$prof --no-first-run --no-default-browser-check --disable-sync --ignore-gpu-blocklist --use-angle=d3d11 --enable-gpu-rasterization --enable-logging --log-file=$prof.log --new-window file:///C:/Pi5/mesa/gl.html edge://gpu`r`n")
'=== edge, everything on the GPU'
InSession "$m\edge-full.cmd" "$prof.log" 'RESULT finished' 30; Start-Sleep 8
Get-Content "$prof.log" | Where-Object { $_ -match 'CONSOLE.*RESULT' } | ForEach-Object { ($_ -replace '.*"RESULT','RESULT' -replace '", source.*','') }
foreach($x in Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*edge-full*' -and $_.CommandLine -match 'type=gpu-process' }){ $q=Get-Process -Id $x.ProcessId; "gpu process: mesa=$($q.Modules.ModuleName -contains 'pi5_d3d10.dll') args=$([regex]::Matches($x.CommandLine,'--(use-gl|use-angle|disable-gpu[a-z-]*)=?[a-z0-9-]*').Value -join ' ')" }
Get-Content "$prof.log" | Where-Object { $_ -match 'ERROR|WARNING|FATAL' -and $_ -match 'gpu|angle|gl|viz|D3D|compos' -and $_ -notmatch 'oneauth|ReadPixels|CONSOLE' } | ForEach-Object { ($_ -replace '^\[[^\]]*?:(ERROR|WARNING|FATAL):','$1 ').Substring(0,[Math]::Min(230,($_ -replace '^\[[^\]]*?:(ERROR|WARNING|FATAL):','$1 ').Length)) } | Group-Object | Sort-Object Count -Descending | Select-Object -First 14 | ForEach-Object { "$($_.Count)x $($_.Name)" }
