# a GPU step from the loader: -name N; waits for the run in -after to end
param([string]$name='gpu',[string]$after='',[string]$env2='')
if($after){ while(-not (gc $after -ErrorAction SilentlyContinue | sls '^LOG')){ Start-Sleep 3 } }
$t0=Get-Date
wsl -d Ubuntu -u root -- bash -c "$env2 CCT=1 NOCCT=1 EMMC=1 RD=emmc0 CPUS=3 ARGS='applog=1' bash /mnt/d/ios-port/shim/build_xnu.sh 2>&1 | grep -iE 'error'"
if((gi D:\ios-port\shim\boot_xnu.img).LastWriteTime -lt $t0){ 'image not built'; exit 1 }
& D:\ios-port\shim\run.ps1 -name $name -wait 20
(gc D:\ios-port\logs\runs\last.txt | sls 'gpu|excep' | % { $_.Line }) -join "`n"
'ALLDONE'