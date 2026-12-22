# after run 16: the next one, the A53s as fast as VDD_MX allows
while(-not (gc D:\ios-port\logs\all16.out -ErrorAction SilentlyContinue | sls '^LOG')){ Start-Sleep 5 }
Start-Sleep 3
& D:\ios-port\shim\all.ps1 -name ipad_a53_max -cpus 3 -rd emmc0 -args2 'applog=1 park_small=0 memhole_start=0x84000000 memhole_end=0xa0400000' -kernel 0 *> D:\ios-port\logs\all17.out
