# tests.ps1 N [-nobuild] [-ret S]: one hardware test of the Tab S2, start to finish.
#   Tablet in TWRP, USB to this PC. Builds the image (current kernel), checks battery, flashes boot, runs it,
#   waits for the automatic return to TWRP, pulls the RAM log, filters it, saves logs\tests\tN_*.txt.
#   N: 1 battery, 2 flip, 3 usb, 4 wifi scan, 5 wifi join, 6 probes, 7 youtube (all passing parts together)
#   tests.ps1 list | tests.ps1 restore (flash the last known good image)
param([string]$n='list',[switch]$nobuild,[int]$ret=0)
$ErrorActionPreference='Continue'
$S='YOUR_SERIAL'; $root='D:\ios-port'; $good="$root\good"; $out="$root\logs\tests"; New-Item -ItemType Directory -Force $out | Out-Null
$T=@{
 '1'=@{name='t1_battery';  ret=900; args='chg_ma=1500';                 grep='^battery:|panic\(';             look='battery % in status bar rises on the wall charger; log: battery: lines, current > 0 mA'}
 '2'=@{name='t2_flip';     ret=600; args='fb_flip_t813=1 glturn=1';     grep='flipping|^fps:|glturn|^battery:|panic\('; look='no tearing/glitches while swiping; log: "flipping (Tab S2): 3 buffers", fps lines with turned > 0'}
 '3'=@{name='t3_usb';      ret=600; args='usb_net=1 net_trace=60 venus_boot=1 fb_flip_t813=1 tour=1 applog=0';                   grep='^usb: [tD]|^venus: (way|the im|Trust|THE)|flipping|^fps|^tour|kick counter|panic\(';            look='PC gets a CDC NCM adapter; ping 192.168.7.2 answers (script does it)'}
 '4'=@{name='t4_wifi_scan';ret=150; args='wifi_sdio=12 wifi_scan=1';    grep='^sdio:|^lx:|ath10k|^wifi:|^sta|panic\('; look='nothing on screen; log: "ath10k IS UP" then networks heard'}
 '5'=@{name='t5_wifi_join';ret=600; args='wifi_sdio=12 wifi_mac=02:00:00:00:00:01 fb_flip_t813=1 glblit=0 venus_boot=1 applog=0';                grep='^sdio:|^lx:|ath10k|^wifi:|^sta|JOINED|panic\('; look='Wi-Fi icon, Settings > Wi-Fi shows your network, Safari opens a page; log: THE NETWORK OF THE FILE IS JOINED'}
 '6'=@{name='t6_probes';   ret=90;  args='snd_probe=1 venus_probe=1';   grep='^snd:|^tz:|panic\(';                look='nothing on screen; log: RT5659 vendor 0x10ec?, tz ANSWERS?, PAS 1 / 9 supported?'}
 '8'=@{name='t8_flip_only'; ret=600; args='fb_flip_t813=1 tour=80 venus_boot=1 venus_test=1 applog=0'; grep='flipping|^fps:|^venus: (hard|THE|buff|dec|pict|FILM|not|event|mess|prop|the b|\()|panic\(cpu'; look='flip without the GPU turn'}
 '9'=@{name='t9_combo'; ret=150; args='usb_net=1 wifi_sdio=12 wifi_scan=1 wifi_mac=02:00:00:00:00:01 applog=0'; grep='^usb:|^sdio:|^lx:|ath10k|^wifi:|^sta|^venus:|panic\('; look='USB + Wi-Fi scan + sound/video probes, read only'}
 '10'=@{name='t10_venus'; ret=90; args='venus_boot=1 venus_test=1 applog=0'; grep='^venus: |panic\(cpu'; look='video core start, read the log'}
 '11'=@{name='t11_cc'; ret=200; args='fb_flip_t813=1 tour=155 tour_end=1 applog=0'; grep='^fps:|panic\(cpu'; look='tour, then Control Center: screenshot'}
 '12'=@{name='t12_ccfast'; ret=200; args='fb_flip_t813=1 tour=155 tour_end=1 glblit=0 applog=0'; grep='^fps:|panic\(cpu'; look='the same, drawn into the surface directly'}
 '13'=@{name='t13_nofetch'; ret=205; args='fb_flip_t813=1 tour=155 tour_end=1 glfetch=0 glblit=0'; grep='^fps:|framebuffer_fetch|vibrant|colour matrix|panic\(cpu'; look='Control Center without the fetch extension'}
 '14'=@{name='t14_trace'; ret=172; args='fb_flip_t813=1 tour=128 tour_end=3 glblit=0 glcensus=1 gltrace_up=161 gltrace_small=1 gltrace_frames=200 gltrace_shaders=1 gltrace_uniforms=1 gltrace_look=1 gltrace_place=0,0,3000,3000'; grep='gl-at:|census|panic\(cpu'; look='what draws a Control Center tile'}
 '16'=@{name='t16_notif'; ret=172; args='fb_flip_t813=1 tour=128 tour_end=4 glblit=0'; grep='^fps:|panic\(cpu'; look='the notifications: screenshot'}
 '17'=@{name='t17_vt'; ret=110; args='fb_flip_t813=1 venus_boot=1 vt_test=1'; grep='video:|vt_test|venus: THE|^fps:|panic\(cpu'; look='VideoToolbox in the video core'}
 '18'=@{name='t18_cc'; ret=172; args='fb_flip_t813=1 tour=128 tour_end=3 glblit=0 glcensus=1 cputop=10'; grep='^fps:|panic\(cpu|census|iOS 15|program of ours'; look='Control Center, colours held'}
 '19'=@{name='t19_hunt'; ret=168; args='fb_flip_t813=1 tour=128 tour_end=3 glblit=0 glhunt=1'; grep='glhunt|panic\(cpu'; look='which draw loses red'}
 '20'=@{name='t20_all'; ret=215; args='fb_flip_t813=1 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 cputop=10'; grep='^fps:|panic\(cpu|cputop|video:'; look='everything together'}
 '21'=@{name='t21_user'; ret=2400; args='fb_flip_t813=1 glblit=0 venus_boot=1 usb_net=1 applog=0'; grep='panic\(cpu'; look='for the user: 40 minutes'}
 '22'=@{name='t22_turn'; ret=200; args='fb_flip_t813=1 glblit=0 glturn=1 tour=128 tour_end=1 applog=0 cputop=10'; grep='^fps:|panic\(cpu|cputop|scanout|^snd:'; look='frames turned by the GPU'}
 '23'=@{name='t23_home'; ret=175; args='fb_flip_t813=1 glblit=0 glturn=1 tour=128 tour_end=5'; grep='panic\(cpu'; look='the home screen: screenshot'}
 '24'=@{name='t24_native'; ret=185; args='fb_flip_t813=1 fb_native=1 glblit=0 tour=128 tour_end=1'; grep='^fps:|panic\(cpu'; look='drawn in the panel orientation (1)'}
 '25'=@{name='t25_native2'; ret=185; args='fb_flip_t813=1 fb_native=2 glblit=0 tour=128 tour_end=1'; grep='^fps:|panic\(cpu'; look='drawn in the panel orientation (2)'}
 '26'=@{name='t26_all'; ret=215; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 cputop=10'; grep='^fps:|panic\(cpu|cputop|scanout'; look='everything together, native orientation'}
 '27'=@{name='t27_park'; ret=205; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 cputop=10 park_small=1'; grep='^fps:|PANIC: |soc:|a72:'; look='the interface on the fast cores'}
 '28'=@{name='t28_prof'; ret=195; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 hakios_prof=backboardd'; grep='dprof'; look='where the window server spends its time'}
 '30'=@{name='t30_600'; ret=205; mhz=600; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 cputop=10 park_small=1'; grep='^fps:|panic\(cpu|gpu: MHz|gpu: core clock'; look='the GPU at 600 MHz'}
 '31'=@{name='t31_light'; ret=205; mhz=600; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=3 applog=0 cputop=10 park_small=1 backlight=2 bl_backend=soft bl_level=700 bl_trace=1'; grep='^fps:|panic\(cpu|light \(Tab|backlight|hakios-brightness'; look='brightness'}
 '32'=@{name='t32_a72_84'; ret=205; mhz=600; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 cputop=10 park_small=1 backlight=2 bl_backend=soft bl_level=800 a72=84'; grep='^fps:|panic\(cpu|a72:|soc:|light sensor'; look='A72 at 1613 MHz'}
 '33'=@{name='t33_a72_94'; ret=205; mhz=600; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 cputop=10 park_small=1 backlight=2 bl_backend=soft bl_level=800 a72=94'; grep='^fps:|panic\(cpu|a72:|soc:|light sensor'; look='A72 at 1805 MHz'}
 '34'=@{name='t34_time'; ret=205; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 a72=94 touch_lat=1 gpu_log=1'; grep='^fps:|PANIC: |^a72:'; look='where each frame spends its time'}
 '35'=@{name='t35_heavy'; ret=203; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 park_small=1 a72=94 gltrace_heavy=186 gltrace_place=-9999,-9999,9999,9999 gltrace_shaders=1 gltrace_uniforms=1'; grep='^fps:|PANIC: |gltrace_heavy'; look='what a slow frame draws'}
 '36'=@{name='t36_tile'; ret=205; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 a72=94 touch_lat=1 gpu_log=1 glenv=FD_MESA_DEBUG=sysmem,ttile'; grep='^fps:|PANIC: |^a72:'; look='tiled textures'}
 '37'=@{name='t37_cost'; ret=205; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 park_small=1 a72=94 glcost=1'; grep='^fps:|PANIC: |cost:'; look='what each GL call costs'}
 '38'=@{name='t38_tc'; ret=205; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 a72=94 touch_lat=1 gpu_log=1 glenv=HAKIOS_TC=1'; grep='^fps:|PANIC: |^a72:'; look='the GL driver on its own thread'}
 '39'=@{name='t39_slider'; ret=175; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=140 tour_end=5 applog=0 park_small=1 a72=94 backlight=2 bl_backend=soft bl_level=700 snd_probe=3'; grep='^fps:|PANIC: |backlight|snd:|light \(Tab'; look='brightness slider and codec'}
 '40'=@{name='t40_notile'; ret=165; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=1 applog=0 park_small=1 a72=94 backlight=2 bl_backend=soft bl_level=700 glenv=FD_MESA_DEBUG=sysmem'; grep='PANIC: '; look='without tiled textures'}
 '42'=@{name='t42_film'; ret=215; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 a72=94 rec_secs=14 rec_at=171 rec_mb=640 rec_step=3 rec_card=1'; grep='^fps:|PANIC: |recording|^sd: '; look='a film of the screen onto the microSD card'}
 '43'=@{name='t43_sound'; ret=150; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 applog=0 park_small=1 a72=94 snd=2'; grep='^snd: |PANIC: |hakios-audio|tz>'; look='sound: a tone from the speakers'}
 '44'=@{name='t44_all'; ret=205; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 a72=94 snd=2 sensors=2 touch_lat=1'; grep='^fps:|^soc:|^a72:|PANIC: |^snd: |^imu: |hakios-audio'; look='sound, motion sensor, faster GL library, swipes'}
 '45'=@{name='t45_plugin'; ret=190; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 a72=94 snd=2 sensors=2 var_apfs=1 apfs_lazy=1'; grep='^fps:|PANIC: |^snd: |^imu: |var_ram|apfs-rw|^sd: |hakios-audio|plug-in|HakiosAudio'; look='sound from iPadOS, motion sensor'}
 '46'=@{name='t46_cc'; ret=180; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=3 park_small=1 a72=94 gltrace_heavy=158 gltrace_place=-9999,-9999,9999,9999 gltrace_shaders=1 gltrace_uniforms=0 glcost=1'; grep='^fps:|PANIC: |gltrace_heavy|cost:'; look='what Control Center costs'}
 '47'=@{name='t47_ccprof'; ret=190; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=3 applog=0 park_small=1 a72=94 hakios_prof=backboardd'; grep='^fps:|dprof: \S+: \d+ samples'; look='where Control Center spends its time'}
 '48'=@{name='t48_cctime'; ret=185; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=3 applog=0 park_small=1 a72=94 touch_lat=1 gpu_log=1'; grep='^fps:|^a72:|FinishObject'; look='Control Center, frame by frame'}
 '49'=@{name='t49_var'; ret=175; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=1 applog=0 park_small=1 a72=94 snd=1 sensors=2 var_apfs=1 apfs_lazy=1'; grep='PANIC: |^fps:'; look='the second start with the kept data, a picture at the end'}
 '50'=@{name='t50_stuck'; ret=125; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 applog=0 park_small=1 a72=94 var_apfs=1 apfs_lazy=1 stack15=40'; grep='PANIC: '; look='where SpringBoard waits with the kept data'}
 '51'=@{name='t51_cc600'; ret=185; mhz=600; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=3 applog=0 park_small=1 a72=94 touch_lat=1 gpu_log=1'; grep='^fps:'; look='Control Center, GPU at 600'}
 '52'=@{name='t52_tc'; ret=185; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=1 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1'; grep='^fps:|^soc:|HakiosGPU: (wait|a wait|THE)'; look='Mesa on a thread of its own: swipes, then Control Center'}
 '53'=@{name='t53_notc'; ret=185; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=1 applog=0 park_small=1 a72=94'; grep='^fps:|^soc:'; look='the same without'}
 '54'=@{name='t54_tcstack'; ret=170; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 stack15=105'; grep='^fps:'; look='where the window server waits with HAKIOS_TC'}
 '55'=@{name='t55_tcswipe'; ret=205; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 touch_lat=1 gpu_log=1'; grep='^fps:|^soc:'; look='swipes, Mesa on a thread of its own'}
 '56'=@{name='t56_tccc'; ret=185; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=3 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 touch_lat=1 gpu_log=1'; grep='^fps:|^soc:'; look='Control Center, Mesa on a thread of its own'}
 '57'=@{name='t57_tcswipe600'; ret=205; mhz=600; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 touch_lat=1 gpu_log=1'; grep='^fps:|^soc:'; look='swipes, own thread, GPU 600'}
 '58'=@{name='t58_tccc600'; ret=185; mhz=600; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=3 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 touch_lat=1 gpu_log=1'; grep='^fps:|^soc:'; look='Control Center, own thread, GPU 600'}
 '61'=@{name='t61_cclook'; ret=163; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=118 tour_end=3 applog=0 park_small=1 a72=94 glflush=1'; grep='PANIC: '; look='Control Center with glflush=1'}
 '62'=@{name='t62_cclook'; ret=163; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=118 tour_end=3 applog=0 park_small=1 a72=94 glenv=HAKIOS_GLERR=1'; grep='PANIC: '; look='Control Center with glenv=HAKIOS_GLERR=1'}
 '63'=@{name='t63_cclook'; ret=163; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=118 tour_end=3 applog=0 park_small=1 a72=94 glenv=FD_MESA_DEBUG=sysmem'; grep='PANIC: '; look='Control Center with glenv=FD_MESA_DEBUG=sysmem'}
 '64'=@{name='t64_cclook'; ret=163; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=118 tour_end=3 applog=0 park_small=1 a72=94 glconvert=1'; grep='PANIC: '; look='Control Center with glconvert=1'}
 '70'=@{name='t70_all'; ret=215; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=6 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 backlight=2 bl_backend=soft bl_level=1000 bl_auto=1'; grep='^fps:|^soc:|PANIC: |^imu: (face|port|land)|hakios-audio|backlight|^snd: (the stream|[0-9])|glFinish'; look='everything together, the lock sound'}
 '71'=@{name='t71_settled'; ret=400; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=330 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2'; grep='^fps:|^soc:|PANIC: '; look='swipes five minutes after the start'}
 '72'=@{name='t72_wifi_dry'; ret=200; args='wifi_sdio=12 wifi_mac=02:00:00:00:00:01 fb_flip_t813=1 fb_native=2 glblit=0 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1'; grep='^sdio:|^lx:|ath10k|^wifi:|^sta|80211|JOINED|PANIC: '; look='Wi-Fi with a made-up key: the access point must answer and refuse'}
 '65'=@{name='t65_cclook'; ret=150; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=105 tour_end=3 applog=0 park_small=1 a72=94 glfinish=1'; grep='PANIC: '; look='Control Center with glfinish=1'}
 '66'=@{name='t66_cclook'; ret=150; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=105 tour_end=3 applog=0 park_small=1 a72=94 glenv=HAKIOS_GLERR=1'; grep='PANIC: '; look='Control Center with glenv=HAKIOS_GLERR=1'}
 '73'=@{name='t73_wifi_settings'; ret=200; args='tour=60 tour_end=2 wifi_sdio=12 wifi_mac=02:00:00:00:00:01 fb_flip_t813=1 fb_native=2 glblit=0 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1'; grep='^sdio:|^lx:|ath10k|^wifi:|^sta|80211|JOINED|PANIC: '; look='Wi-Fi with a made-up key: the access point must answer and refuse'}
 '67'=@{name='t67_cclook'; ret=172; args='fb_flip_t813=1 glblit=0 tour=128 tour_end=3 glcensus=1'; grep='PANIC: |iOS 15|program of ours'; look='Control Center with fb_flip_t813=1 glblit=0 tour=128 tour_end=3 glcensus=1'}
 '68'=@{name='t68_cclook'; ret=172; args='fb_flip_t813=1 fb_native=2 glblit=0 tour=128 tour_end=3 a72=94'; grep='PANIC: |iOS 15|program of ours'; look='Control Center with fb_flip_t813=1 fb_native=2 glblit=0 tour=128 tour_end=3 a72=94'}
 '74'=@{name='t74_wifi_settings'; ret=200; args='tour=60 tour_end=2 wifi_sdio=12 wifi_mac=02:00:00:00:00:01 fb_flip_t813=1 fb_native=2 glblit=0 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1'; grep='^sdio:|^lx:|ath10k|^wifi:|^sta|80211|JOINED|PANIC: '; look='Wi-Fi with a made-up key: the access point must answer and refuse'}
 '75'=@{name='t75_wifi_settings'; ret=150; args='tour=60 tour_end=2 wifi_sdio=12 wifi_mac=02:00:00:00:00:01 fb_flip_t813=1 fb_native=2 glblit=0 applog_name=wifid park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1'; grep='^sdio:|^lx:|ath10k|^wifi:|^sta|80211|JOINED|PANIC: '; look='Wi-Fi with a made-up key: the access point must answer and refuse'}
 '76'=@{name='t76_wifi_ui'; ret=150; args='tour=75 taps=446:285:15,120:230:14,300:175:20 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 fb_flip_t813=1 fb_native=2 glblit=0 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1'; grep='sets 10|sets 20|JOINED|PANIC: '; look='Settings, Wi-Fi: the networks'}
 '77'=@{name='t77_wifi_ui'; ret=180; args='tour=75 taps=446:285:15,120:230:14,300:175:20 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 fb_flip_t813=1 fb_native=2 glblit=0 applog_name=Preferences,securityd park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1'; grep='sets 10|sets 20|JOINED|PANIC: '; look='Settings, Wi-Fi: the networks'}
 '78'=@{name='t78_home'; ret=600; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 tour=200 taps=446:285:20,300:760:3'; grep='^fps:|^soc:|PANIC: |ends by|audio|sets 20|JOINED|^imu|battery'; look='everything together for ten minutes'}
 '69'=@{name='t69_cclook'; ret=163; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=118 tour_end=3 applog=0 park_small=1 a72=94'; grep='PANIC: '; look='Control Center'}
 '79'=@{name='t79_bt'; ret=110; args='fb_flip_t813=1 fb_native=2 glblit=0 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog_name=SBRendererService park_small=1 a72=94 var_apfs=1 apfs_lazy=1 bt=25'; grep='PANIC: |ends by|^bt:|SBRenderer'; look='Bluetooth asked; why SBRendererService ends'}
 '80'=@{name='t80_bt'; ret=155; args='fb_flip_t813=1 fb_native=2 glblit=0 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 bt=14 bt_trace=60 tour=70 taps=446:285:30,120:264:30'; grep='PANIC: |ends by|^bt|bluetooth'; look='Bluetooth in Settings'}
 '81'=@{name='t81_bt'; ret=75; args='fb_flip_t813=1 fb_native=2 glblit=0 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 bt=14 bt_trace=60'; grep='PANIC: |^bt|luetooth'; look='Bluetooth firmware'}
 '82'=@{name='t82_bt'; ret=155; args='fb_flip_t813=1 fb_native=2 glblit=0 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog_name=bluetoothd park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 bt=14 bt_trace=60 tour=70 taps=446:285:30,120:264:30'; grep='PANIC: |ends by|^bt|bluetooth'; look='Bluetooth in Settings'}
 '83'=@{name='t83_bt'; ret=155; args='fb_flip_t813=1 fb_native=2 glblit=0 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 bt=1 bt_trace=60 tour=70 taps=446:285:30,120:264:30'; grep='PANIC: |ends by|^bt|bluetooth'; look='Bluetooth in Settings'}
 '84'=@{name='t84_apps'; ret=225; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 bt=10 bt_trace=40 tour=85 taps=446:285:12,120:600:1:120:250,120:600:1:120:250,120:300:1:120:650,120:300:1:120:650,400:600:1:400:250,400:300:1:400:650,h:0:3,260:716:12,300:600:1:300:250,300:300:1:300:650,h:0:3,317:716:12,300:600:1:300:250,h:0:3,200:716:8,h:0:3'; grep='PANIC: |^tour|^bt|^sd:|^keys'; look='Settings, Safari, Photos, Messages: frames'}
 '88'=@{name='t88_cc'; ret=165; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 sd_files=1 staged_apps=1 tour=128 tour_end=1'; grep='^staged|PANIC: |vibrant|^sd:'; look='Control Center tiles'}
 '87'=@{name='t87_merge'; ret=240; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2  glenv=HAKIOS_MERGE=1 sd_files=1 staged_apps=1 tour=85 taps=446:285:12,120:600:1:120:250,120:600:1:120:250,120:300:1:120:650,120:300:1:120:650,400:600:1:400:250,400:300:1:400:650,h:0:3,260:716:12,300:600:1:300:250,300:300:1:300:650,h:0:3,317:716:12,300:600:1:300:250,h:0:3,200:716:8,h:0:3,500:400:4:120:400'; grep='^staged|PANIC: |^tour|^bt|^sd:|^keys'; look='Settings, Safari, Photos, Messages: frames'}
 '89'=@{name='t89_lean'; ret=240; kernel='mach.lean.t813'; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2  sd_files=1 staged_apps=1 tour=85 taps=446:285:12,120:600:1:120:250,120:600:1:120:250,120:300:1:120:650,120:300:1:120:650,400:600:1:400:250,400:300:1:400:650,h:0:3,260:716:12,300:600:1:300:250,300:300:1:300:650,h:0:3,317:716:12,300:600:1:300:250,h:0:3,200:716:8,h:0:3,500:400:4:120:400'; grep='^staged|PANIC: |^tour|^bt|^sd:|^keys'; look='Settings, Safari, Photos, Messages: frames'}
 '90'=@{name='t90_cool'; ret=240; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2  sd_files=1 staged_apps=1 tour=85 taps=446:285:12,120:600:1:120:250,120:600:1:120:250,120:300:1:120:650,120:300:1:120:650,400:600:1:400:250,400:300:1:400:650,h:0:3,260:716:12,300:600:1:300:250,300:300:1:300:650,h:0:3,317:716:12,300:600:1:300:250,h:0:3,200:716:8,h:0:3,500:400:4:120:400'; grep='^staged|PANIC: |^tour|^bt|^sd:|^keys'; look='Settings, Safari, Photos, Messages: frames'}
 '91'=@{name='t91_wifi'; ret=240; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2  sd_files=1 staged_apps=1 t813_wdt=20 tour=85 taps=446:285:12,120:600:1:120:250,120:600:1:120:250,120:300:1:120:650,120:300:1:120:650,400:600:1:400:250,400:300:1:400:650,h:0:3,260:716:12,300:600:1:300:250,300:300:1:300:650,h:0:3,317:716:12,300:600:1:300:250,h:0:3,200:716:8,h:0:3,500:400:4:120:400'; grep='JOINED|invalid msdu|TOO HOT|watchdog|soc: \d|^staged|PANIC: |^tour|^bt|^sd:|^keys'; look='Settings, Safari, Photos, Messages: frames'}
 '93'=@{name='t93_gov'; ret=300; kernel='mach.lean.t813'; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 sd_files=1 staged_apps=1 t813_wdt=20 cputop=10 tour=95 taps=480:716:10,400:600:1:400:250,400:300:1:400:650,h:0:4,102:716:25,300:600:1:300:250,300:300:1:300:650,h:0:4,120:300:1:500:300'; grep='PANIC|TOO HOT|JOINED|refresh:|soc: \d|soc: .*display|a53:'; look='the governor, Safari, then rest'}
 '94'=@{name='t94_safari'; ret=270; kernel='mach.lean.t813'; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 sd_files=1 staged_apps=1 t813_wdt=20 cputop=10 tour=95 taps=473:720:12,530:98:12,400:600:1:400:250,400:300:1:400:650,h:0:4,102:716:25,300:600:1:300:250,300:300:1:300:650,h:0:4,120:300:1:500:300'; grep='ends by signal 4|a64emu|PANIC|TOO HOT|JOINED|refresh:|soc: \d|soc: .*display|a53:'; look='the governor, Safari, then rest'}
 '95'=@{name='t95_safari'; ret=230; kernel='mach.lean.t813'; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 sd_files=1 staged_apps=1 t813_wdt=20 cputop=10 tour=95 hakios_prof=kernel_task taps=102:716:25,300:600:1:300:250,300:300:1:300:650,h:0:30'; grep='ends by signal 4|a64emu|PANIC|TOO HOT|JOINED|refresh:|soc: \d|soc: .*display|a53:'; look='the governor, Safari, then rest'}
 '92'=@{name='t92_video'; ret=240; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2  sd_files=1 staged_apps=1 t813_wdt=20 tour=85 taps=446:285:12,120:600:1:120:250,120:600:1:120:250,120:300:1:120:650,120:300:1:120:650,400:600:1:400:250,400:300:1:400:650,h:0:3,260:716:12,300:600:1:300:250,300:300:1:300:650,h:0:3,317:716:12,300:600:1:300:250,h:0:3,200:716:8,h:0:3,500:400:4:120:400'; grep='SpringBoard: no|JOINED|invalid msdu|TOO HOT|watchdog|soc: \d|^staged|PANIC: |^tour|^bt|^sd:|^keys'; look='Settings, Safari, Photos, Messages: frames'}
 '85'=@{name='t85_home20'; ret=165; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 glframes=1 gpu_log=1 tour=85 taps=446:285:9,h:0:4,317:716:5,h:0:9'; grep='PANIC: |^tour|^sd:'; look='why home is at 20 fps after an app'}
 '86'=@{name='t86_sd'; ret=130; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=02:00:00:00:00:01 applog=0 park_small=1 a72=94 glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 sd_files=1 tour=80 taps=410:716:14'; grep='PANIC: |^sd:|apfs-rw|var_ram:'; look='the card in Files'}
 '41'=@{name='t41_tile'; ret=165; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 tour_end=1 applog=0 park_small=1 a72=94 backlight=2 bl_backend=soft bl_level=700'; grep='PANIC: '; look='with tiled textures'}
 '29'=@{name='t29_flush'; ret=195; args='fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 tour=128 park_small=1 glcensus=1 cputop=10'; grep='^fps:|panic\(cpu|flushes'; look='who flushes'}
 '15'=@{name='t15_sysmem'; ret=203; args='fb_flip_t813=1 tour=155 tour_end=1 glblit=0 applog=0 glenv=FD_MESA_DEBUG=sysmem'; grep='^fps:|panic\(cpu'; look='Control Center without tiled rendering'}
 '7'=@{name='t7_youtube';  ret=1200;args='fb_flip_t813=1 glturn=1 wifi_sdio=12'; grep='^wifi:|JOINED|^fps:|^battery:|panic\('; look='Safari > m.youtube.com plays (software decode: low res, no sound yet)'}
}
function adbr { & adb -s $S @args 2>&1 }
function inTwrp { [bool](adb devices | Select-String "$S\s+recovery") }
if($n -eq 'list'){ $T.Keys | sort | % { "{0} {1,-14} RET {2,4}s  {3}`n    look: {4}" -f $_,$T[$_].name,$T[$_].ret,$T[$_].args,$T[$_].look }; exit }
if($n -eq 'log'){ $f="$out\manual_$(Get-Date -Format HHmmss).txt"; cmd /c "adb -s $S pull /sys/fs/pstore/console-ramoops-0 $f"; $f; exit }
if($n -eq 'restore'){ if(-not (inTwrp)){'tablet not in TWRP'; exit 1}; adbr push "$good\boot_good_59fps.img" /tmp/s.img | Out-Null; adbr shell 'dd if=/tmp/s.img of=/dev/block/bootdevice/by-name/boot bs=1M; sync'; 'restored boot_good_59fps (not rebooted)'; exit }
$t=$T[$n]; if(-not $t){ "no test $n"; exit 1 }; if($ret){ $t.ret=$ret }

# 1. preconditions
if(-not (inTwrp)){ 'Tablet is not in TWRP on USB. Vol up+Home+Power to enter TWRP, then run again.'; exit 1 }
$capt=((adbr shell 'cat /sys/class/power_supply/battery/capacity 2>/dev/null') -join '').Trim(); if($capt -match '^\d+$' -and [int]$capt -gt 0){ "battery in TWRP: $capt %"; if([int]$capt -lt 25){ 'Below 25 %: charge first.'; exit 1 } } else { 'battery % not readable in TWRP: skipping the check (the kernel battery guard still protects)' }
if($n -eq '5' -or $n -eq '7'){
  if(-not (Test-Path "$root\wlanfw\network")){ "Write $root\wlanfw\network first: line 1 Wi-Fi name, line 2 password."; exit 1 }
  $l=@(gc "$root\wlanfw\network"); if($l.Count -lt 2 -or $l[1].Length -lt 8){ 'network file: need 2 lines, password 8..63 chars'; exit 1 }
  wsl -d Ubuntu -u root -- bash /root/ios/gl/mkimg.sh | Select-Object -Last 1
}
# 2. image (fresh, so it holds the current kernel and these boot-args)
$img="$good\$($t.name).img"
if(-not $nobuild){ & "$root\shim\mkgood.ps1" -more $t.args -name $t.name -ret $t.ret -kernel "$($t.kernel)" -mhz $(if($t.mhz){$t.mhz}else{480}) | Out-Null }
if(-not (Test-Path $img)){ "image $img missing"; exit 1 }
# 3. flash + run
adbr push $img /tmp/s.img | Out-Null
$dd=adbr shell 'dd if=/tmp/s.img of=/dev/block/bootdevice/by-name/boot bs=1M 2>&1 | tail -n 1; sync'; "flash: $dd"
adbr reboot | Out-Null; $t0=Get-Date; "running $($t.name) for $($t.ret) s. LOOK: $($t.look)"
# 3b. live part of test 3: the USB network
if($n -eq '3'){
  $ad=$null; for($i=0;$i -lt [int]($t.ret/5) -and -not $ad;$i++){ Start-Sleep 5; $ad=Get-NetAdapter -ErrorAction SilentlyContinue | ? { $_.InterfaceDescription -match 'NCM|Remote NDIS|USB Ethernet' } | select -First 1 }
  if(-not $ad){ 'USB: no NCM adapter appeared on the PC in 5 min' } else {
    "USB: adapter '$($ad.Name)' ($($ad.InterfaceDescription)) status $($ad.Status)"
    Start-Sleep 8; "PC address: $((Get-NetIPAddress -InterfaceIndex $ad.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue).IPAddress)"
    $pg=$false; for($k=0;$k -lt 4 -and -not $pg;$k++){ Start-Sleep 5; $pg=Test-Connection 192.168.7.2 -Count 2 -Quiet }; "ping 192.168.7.2: $pg"; "ssh port 22 open: $((Test-NetConnection 192.168.7.2 -Port 22 -WarningAction SilentlyContinue).TcpTestSucceeded)"
  }
}
# 4. wait for the return to TWRP (RET + 5 min margin)
$limit=$t.ret+300; while(-not (inTwrp)){ if(((Get-Date)-$t0).TotalSeconds -gt $limit){ 'Did not return to TWRP in time: force reboot (Power+Vol down), then Vol up+Home+Power into TWRP, then: tests.ps1 log'; break }; Start-Sleep 5 }
# 5. log
$f="$out\$($t.name)_$(Get-Date -Format HHmmss).txt"
for($i=0;$i -lt 10;$i++){ Start-Sleep 3; cmd /c "adb -s $S pull /sys/fs/pstore/console-ramoops-0 $f >nul 2>&1"; if((Test-Path $f) -and (gi $f).Length -gt 0){break} }
if(-not (Test-Path $f)){ 'no RAM log (pstore empty: a hard reset loses it)'; exit 1 }
Copy-Item $f "$root\logs\runs\last.txt" -Force
$a=[IO.File]::ReadAllText($f,[Text.Encoding]::GetEncoding(28591)) -split "`n"
"--- $($t.name): $($a.Count) lines, filter /$($t.grep)/"; $p='';$k=0
$a | Select-String $t.grep | % { $l=$_.Line.Substring(0,[Math]::Min(220,$_.Line.Length)); if($l -eq $p){$k++}else{ if($k){"   (x$k more)"};$k=0;$p=$l;$l} } | select -First 110
"--- full log: $f"
"$(Get-Date) test $n $($t.name) ret $($t.ret) log $f" | Add-Content "$out\README.txt"

























