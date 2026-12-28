$ProgressPreference='SilentlyContinue'
$m='C:\Pi5\mesa'; $d='C:\Windows\System32\DriverStore\FileRepository\pi5graphics.inf_arm64_ebc1ba54a6ebdec0'
foreach($n in 'pi5_d3d10.dll','pi5_d3d.exe'){ if(Test-Path "$m\$n.gz"){ $i=[IO.File]::OpenRead("$m\$n.gz"); $g=New-Object IO.Compression.GZipStream($i,[IO.Compression.CompressionMode]::Decompress); $o=[IO.File]::Create("$m\$n"); $g.CopyTo($o); $o.Close(); $g.Close(); $i.Close() }; "$n $((Get-FileHash "$m\$n").Hash.Substring(0,16))" }
if(Test-Path "$d\pi5_d3d10.dll"){ Get-ChildItem $d -Filter 'pi5_d3d10.dll.*.old' | Remove-Item -ErrorAction SilentlyContinue; Rename-Item "$d\pi5_d3d10.dll" "pi5_d3d10.dll.$(Get-Date -f HHmmss).old" }
Copy-Item "$m\pi5_d3d10.dll" "$d\pi5_d3d10.dll" -ErrorAction Stop
foreach($v in '10.1 0','10.1 6','10.1 7','11.1 0'){
  "=== interface and switches: $v"
  $p=Start-Process "$m\pi5_d3d.exe" -ArgumentList $v -WorkingDirectory $m -RedirectStandardOutput "$m\d3d.txt" -RedirectStandardError "$m\d3d.err" -PassThru -WindowStyle Hidden
  $null=$p.Handle
  if(!$p.WaitForExit(40000)){ $p.Kill(); 'TIMED OUT' }
  $t=@(Get-Content "$m\d3d.txt" | Where-Object { $_ -notmatch '^adapter|ucrtbase|OpenAdapter|SupportedVersions|offering|GetCaps' })
  $f=@($t | Where-Object { $_ -match 'debug: (format|multisample)' } | ForEach-Object { $_ -replace '.*debug: (format )?','' })
  "formats: $($f -join ' | ')"
  $t=@($t | Where-Object { $_ -notmatch 'debug: (format|multisample)' })
  if($t.Count -gt 75){ $t[0..45]; '...'; $t[-29..-1] } else { $t }
  Get-Content "$m\d3d.err" -Tail 12
  "exit $($p.ExitCode)"
}
