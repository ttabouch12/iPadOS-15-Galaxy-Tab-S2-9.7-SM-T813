param([string]$name='run',[int]$wait=60)
# flash shim\boot_xnu.img from TWRP, run it, wait for the automatic return to TWRP, pull the RAM log
$s='YOUR_SERIAL'
adb -s $s push D:\ios-port\shim\boot_xnu.img /tmp/s.img 2>&1 | Out-Null
adb -s $s shell 'dd if=/tmp/s.img of=/dev/block/bootdevice/by-name/boot bs=1M 2>&1 | tail -n 1; sync'
adb -s $s reboot
Start-Sleep $wait
for($w=0;$w -lt 1500;$w+=3){ if(adb devices | Select-String "$s\s+recovery"){break}; Start-Sleep 3 }
$f="D:\ios-port\logs\runs\${name}_$(Get-Date -Format HHmmss).txt"
for($i=0;$i -lt 10;$i++){ Start-Sleep 3; cmd /c "adb -s $s pull /sys/fs/pstore/console-ramoops-0 $f >nul 2>&1"; if((Test-Path $f) -and (Get-Item $f).Length -gt 0){break} }
Copy-Item $f D:\ios-port\logs\runs\last.txt
"LOG $f lines $((gc $f).Count)"
