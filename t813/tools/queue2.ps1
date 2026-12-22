$d='D:\ios-port\logs\tests'
while(-not (Select-String -Path "$d\run17.out" -Pattern 'full log|Did not return' -Quiet -ErrorAction SilentlyContinue)){ Start-Sleep 3 }
& D:\ios-port\shim\cct.ps1 -set '72,32' *> D:\ios-port\logs\cct_cci.out