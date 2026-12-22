# cluster coherency test, one clock setting per pair "A72_L,CCI_L"
param([string[]]$set=@('91,32'))
foreach($s in $set){ $x,$y=$s -split ','; $t0=Get-Date
"=== A72_L=$x CCI_L=$y"
wsl -d Ubuntu -u root -- bash -c "CCT=1 RET=20 A72_L=$x CCI_L=$y EMMC=1 RD=emmc0 CPUS=3 ARGS='applog=1' bash /mnt/d/ios-port/shim/build_xnu.sh 2>&1 | grep -iE 'error'"
if((gi D:\ios-port\shim\boot_xnu.img).LastWriteTime -lt $t0){ 'image not built'; exit 1 }
& D:\ios-port\shim\run.ps1 -name "cct_${x}_${y}" -wait 25
(gc D:\ios-port\logs\runs\last.txt | sls 'result|S2 |cct: core|done|cct: phase|cct:   adds|cct:   lines|cct:   handed|lost|excep|gpu' | % { $_.Line -replace 't813 shim: ','' }) -join '; ' }
'ALLDONE'

