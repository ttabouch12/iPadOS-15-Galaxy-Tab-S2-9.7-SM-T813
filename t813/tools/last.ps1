# the last tablet run: plain text only. last.ps1 LINES
param([int]$n=80,[string]$not='ia key zero|neither clean|^ *lr: |selector|^minisandbox: request .*allowed')
$t=[IO.File]::ReadAllText('D:\ios-port\logs\runs\last.txt',[Text.Encoding]::GetEncoding(28591)) -replace '[^\x09\x0a\x20-\x7e]',''
$t -split "`n" | ? { $_.Trim() -and $_ -notmatch $not } | select -Last $n | % { $_.Substring(0,[Math]::Min(230,$_.Length)) }
