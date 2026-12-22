# w.ps1 NAME SECONDS ARGS: a Wi-Fi run
param($name='wifi',[int]$ret=45,$more='wifi_sdio=12 wifi_scan=1 wifi_debug=0x20')
& D:\ios-port\shim\gl.ps1 $name $ret $more 480 | Out-Null
$a=[IO.File]::ReadAllText('D:\ios-port\logs\runs\last.txt',[Text.Encoding]::GetEncoding(28591)) -split "`n"; $p='';$n=0; $a | sls '^sdio|^lx|ath10k|^sd:|panic\(|^wifi|^sta' | % { $l=$_.Line.Substring(0,[Math]::Min(240,$_.Line.Length)); if($l -eq $p){$n++}else{ if($n){"   (x$n more)"}; $n=0;$p=$l;$l} } | select -First 80