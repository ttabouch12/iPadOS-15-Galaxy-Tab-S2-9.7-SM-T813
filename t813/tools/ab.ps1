# A/B: short runs of iPadOS, the time of the lock screen's frames with each. "label|boot-args|MHz"
param([string[]]$set)
foreach($x in $set){ $l,$m,$mhz=$x -split '\|'; "=== $l ($m) $mhz MHz"; & D:\ios-port\shim\gl.ps1 "ab_$l" 60 $m ([int]$mhz) | Out-Null
$a=[IO.File]::ReadAllText('D:\ios-port\logs\runs\last.txt',[Text.Encoding]::GetEncoding(28591)) -split "`n"
$a | sls 'rpm: .*(taken|step now)|refused|gpu: core|adreno5: \d+ sub|hakios-gl: frame|panic\(|takes commands' | select -First 40 | % { ($_.Line -replace '0 textures.*?in place; ','').Substring(0,[Math]::Min(230,($_.Line -replace '0 textures.*?in place; ','').Length)) } }
'ALLDONE'