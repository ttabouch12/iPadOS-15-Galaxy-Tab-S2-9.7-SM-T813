# after the run whose output is logs\all2.out: its log's name kept, then iPadOS on 7 cores
while(-not (gc D:\ios-port\logs\all2.out -ErrorAction SilentlyContinue | sls '^LOG')){ Start-Sleep 5 }
gc D:\ios-port\logs\all2.out | sls '^LOG' | % Line | Add-Content D:\ios-port\logs\chain.txt
Start-Sleep 5
& D:\ios-port\shim\all.ps1 -name ipad_7c -cpus 7 -rd emmc0 -args2 'applog=1' -kernel 0 *> D:\ios-port\logs\all3.out
