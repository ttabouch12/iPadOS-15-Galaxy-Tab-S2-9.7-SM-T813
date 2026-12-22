# flash_good.ps1 [image]: waits (up to 14 h) for the tablet in TWRP, then flashes the image and starts it
param($img='D:\ios-port\good\boot_good_59fps.img')
$s='YOUR_SERIAL'; for($w=0;$w -lt 50400;$w+=10){ if(adb devices | sls "$s\s+recovery"){break}; Start-Sleep 10 }
adb -s $s push $img /tmp/s.img | Out-Null; adb -s $s shell 'dd if=/tmp/s.img of=/dev/block/bootdevice/by-name/boot bs=1M; sync'; adb -s $s reboot
"$(Get-Date) flashed $img" | Add-Content D:\ios-port\good\README.txt