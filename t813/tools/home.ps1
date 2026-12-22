# home.ps1: the home image from artifacts\mach.lean.t813, onto the tablet (from iPadOS over TWRP), started; waits for the probe
param([string]$extra='')
$a='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 sd_files=1 staged_apps=1 t813_wdt=20 '+$extra
$n='YOUR_SERIAL'
if(-not (adb devices | sls "$n.*recovery")){ & D:\ios-port\shim\totwrp.ps1 | Out-Null; $t=Get-Date; while(((Get-Date)-$t).TotalSeconds -lt 90 -and -not (adb devices | sls "$n.*recovery")){ sleep 1 }; sleep 3
  adb -s $n pull /sys/fs/pstore/console-ramoops-0 ("D:\ios-port\logs\tests\home_"+(Get-Date -f HHmmss)+".txt") | Out-Null }
& D:\ios-port\shim\mkgood.ps1 -name boot_home -more $a.Trim() -kernel mach.lean.t813 | Out-Null
adb -s $n push D:\ios-port\good\boot_home.img /tmp/s.img | Out-Null
adb -s $n shell 'dd if=/tmp/s.img of=/dev/block/bootdevice/by-name/boot bs=1M 2>&1 | tail -n 1; sync'; adb -s $n reboot
$t=Get-Date; sleep 15; while(((Get-Date)-$t).TotalSeconds -lt 90 -and -not (Test-Connection 192.168.7.2 -Count 1 -Quiet)){sleep 1}; "up after $([int]((Get-Date)-$t).TotalSeconds) s, $(Get-Date -f HH:mm:ss)"
