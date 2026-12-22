# wait for the run in progress to leave its log, keep that log's name in logs\chain.txt, then start the next one
while(-not (gc D:\ios-port\logs\all.out -ErrorAction SilentlyContinue | sls '^LOG')){ Start-Sleep 5 }
gc D:\ios-port\logs\all.out | sls '^LOG' | % Line | Add-Content D:\ios-port\logs\chain.txt
Start-Sleep 5
& D:\ios-port\shim\all.ps1 -name ipad_keys -cpus 3 -rd emmc0 -args2 'applog=1' -kernel 0 *> D:\ios-port\logs\all2.out
