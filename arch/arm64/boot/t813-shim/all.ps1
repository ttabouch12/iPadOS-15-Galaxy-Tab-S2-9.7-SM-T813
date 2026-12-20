param([string]$name='run',[string]$cpus='1',[string]$args2='',[int]$kernel=1,[string]$rd='md0')
# kernel (unless 0) -> shim image -> flash, run, pull the log. go.ps1 NAME CPUS "extra boot-args" 0|1
if($kernel){ wsl -d Ubuntu -u root -- bash /mnt/d/ios-port/shim/kbuild.sh; if($LASTEXITCODE -ne 0){exit 1} }
wsl -d Ubuntu -u root -- bash -c "EMMC=$(if($rd -eq 'emmc0'){1}) RD=$rd CPUS=$cpus ARGS='$args2' bash /mnt/d/ios-port/shim/build_xnu.sh 2>&1 | grep -iE 'error|shim [0-9]'"
for($w=0;$w -lt 700;$w+=5){ if(adb devices | Select-String "YOUR_SERIAL\s+recovery"){break}; Start-Sleep 5 }
& D:\ios-port\shim\run.ps1 -name $name