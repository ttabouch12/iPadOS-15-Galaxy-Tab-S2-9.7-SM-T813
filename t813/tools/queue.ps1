$p='D:\ios-port\shim\tests.ps1'; $d='D:\ios-port\logs\tests'
while(-not (Select-String -Path "$d\run21.out" -Pattern 'full log|Did not return' -Quiet)){ Start-Sleep 3 }
& $p 22 *> "$d\run22.out"; & $p 23 *> "$d\run23.out"; & $p 17 *> "$d\run17.out"