# mkgood.ps1 "more boot-args" MHZ NAME: the image to leave on the tablet (runs 12 h, then TWRP), saved in good\
param([string]$more='',[int]$mhz=480,[string]$name='boot_good',[int]$ret=43200,[string]$kernel='')
$a="applog=1 a72=72 gpu=1 gpu_fw=0x23800000 park_small=0 memhole_start=0x84000000 memhole_end=0xa0400000 $more"
if($more -match 'park_small=\d'){ $a=$a.Replace(' park_small=0 ',' ') }; if($more -match 'applog=0'){ $a=$a.Replace('applog=1 ','') }; $t0=Get-Date
if($more -match 'a72='){ $a=$a.Replace('a72=72 ','') }
wsl -d Ubuntu -u root -- bash -c "SHOT=$(if($more -match 'tour_end|taps='){1}) $(if($kernel){"KERNEL_IMG=$kernel "})RET=$ret GPU_MHZ=$mhz GPU=1 RAMDISK=gl.img EMMC=1 RD=emmc0 CPUS=7 ARGS='$a' bash /mnt/d/ios-port/shim/build_xnu.sh 2>&1 | grep -iE 'error'"
if((gi D:\ios-port\shim\boot_xnu.img).LastWriteTime -lt $t0){ 'image not built'; exit 1 }
Copy-Item D:\ios-port\shim\boot_xnu.img "D:\ios-port\good\$name.img" -Force
"$(Get-Date) $name : $mhz MHz, $more" | Add-Content D:\ios-port\good\README.txt; gci D:\ios-port\good


