# night_ab.ps1: FPS of the home screen's swipes under each setting (no one needed), then the known-good image back on the tablet
$out='D:\ios-port\logs\fps_ab.txt'; "=== $(Get-Date)" | Add-Content $out
& D:\ios-port\shim\w.ps1 wifi4 70 'wifi_sdio=12 wifi_scan=1' *> D:\ios-port\logs\wifi4.out
& D:\ios-port\shim\w.ps1 wifi5 70 'wifi_sdio=12 wifi_scan=1 wifi_debug=0x64' *> D:\ios-port\logs\wifi5.out
foreach($x in 'base|','threads2|fb_threads=2','threads1|fb_threads=1','small|fb_small=1','beat0|fb_beat=0','t2beat0|fb_threads=2 fb_beat=0','t2small|fb_threads=2 fb_small=1','base2|'){
  $l,$m=$x -split '\|'; & D:\ios-port\shim\gl.ps1 "ab_$l" 170 "tour=110 $m" 480 | Out-Null
  "$(Get-Date -Format HH:mm) $l ($m)" | Add-Content $out; python D:\ios-port\shim\fpsk.py | Add-Content $out
}
$s='YOUR_SERIAL'; for($w=0;$w -lt 300;$w+=5){ if(adb devices | sls "$s\s+recovery"){break}; Start-Sleep 5 }
adb -s $s push D:\ios-port\good\boot_good.img /tmp/s.img | Out-Null
adb -s $s shell 'dd if=/tmp/s.img of=/dev/block/bootdevice/by-name/boot bs=1M; sync'; adb -s $s reboot
"DONE $(Get-Date): good image on the tablet" | Add-Content $out