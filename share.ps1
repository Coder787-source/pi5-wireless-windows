$ProgressPreference='SilentlyContinue'; $ErrorActionPreference='Stop'
$m='C:\Pi5\mesa'; $r='C:\Windows\System32\DriverStore\FileRepository'; $d="$r\pi5graphics.inf_arm64_ebc1ba54a6ebdec0"
foreach($n in 'pi5_d3d10.dll','Pi5Graphics.sys','pi5_share.exe'){ $i=[IO.File]::OpenRead("$m\$n.gz"); $g=New-Object IO.Compression.GZipStream($i,[IO.Compression.CompressionMode]::Decompress); $o=[IO.File]::Create("$m\$n"); $g.CopyTo($o); $o.Close(); $g.Close(); $i.Close(); "$n $((Get-FileHash "$m\$n").Hash.Substring(0,16))" }
Get-ChildItem $d -Filter 'pi5_d3d10.dll.*.old' | Remove-Item -Force -ErrorAction SilentlyContinue
Rename-Item "$d\pi5_d3d10.dll" "pi5_d3d10.dll.$(Get-Date -f HHmmss).old"; Copy-Item "$m\pi5_d3d10.dll" "$d\pi5_d3d10.dll"
if((Get-FileHash "$d\Pi5Graphics.sys").Hash -ne (Get-FileHash "$m\Pi5Graphics.sys").Hash){
  Copy-Item "$d\Pi5Graphics.sys" "$m\backup\Pi5Graphics.before-share.sys" -Force
  Remove-Item "$d\Pi5Graphics.sys.old" -Force -ErrorAction SilentlyContinue
  $old="Pi5Graphics.sys.$(Get-Date -f HHmmss).old"; Rename-Item "$d\Pi5Graphics.sys" $old
  try { Copy-Item "$m\Pi5Graphics.sys" "$d\Pi5Graphics.sys" } catch { Rename-Item "$d\$old" 'Pi5Graphics.sys'; throw }
}
"driver on disk $((Get-FileHash "$d\Pi5Graphics.sys").Hash.Substring(0,16)) $((Get-AuthenticodeSignature "$d\Pi5Graphics.sys").SignerCertificate.Subject)"
'STAGED'
