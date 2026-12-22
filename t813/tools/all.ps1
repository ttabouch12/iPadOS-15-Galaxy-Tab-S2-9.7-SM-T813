param([string]$name='run',[string]$cpus='1',[string]$args2='',[int]$kernel=1,[string]$rd='md0',[int]$ret=600,[int]$mhz=200)
# kernel (unless 0) -> shim image -> flash, run, pull the log. go.ps1 NAME CPUS "extra boot-args" 0|1
if($kernel){ wsl -d Ubuntu -u root -- bash /mnt/d/ios-port/shim/kbuild.sh; if($LASTEXITCODE -ne 0){exit 1} }
$img="D:\ios-port\shim\boot_xnu.img"; $t0=Get-Date
wsl -d Ubuntu -u root -- bash -c "RET=$ret GPU_MHZ=$mhz $(if($args2 -match 'gpu=1'){'GPU=1 RAMDISK=gl.img '})$(if($args2 -match 'tour='){'SHOT=1 '})EMMC=$(if($rd -eq 'emmc0'){1}) RD=$rd CPUS=$cpus ARGS='$args2' bash /mnt/d/ios-port/shim/build_xnu.sh 2>&1 | grep -iE 'error|shim [0-9]'"
if((gi $img).LastWriteTime -lt $t0){ "image not built: nothing flashed"; exit 1 }
for($w=0;$w -lt 700;$w+=5){ if(adb devices | Select-String "YOUR_SERIAL\s+recovery"){break}; Start-Sleep 5 }
& D:\ios-port\shim\run.ps1 -name $name