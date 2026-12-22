param([string]$n,[string]$pat,[int]$max=60)
$g=(gci "D:\ios-port\logs\tests\t${n}_*.txt" | sort LastWriteTime | select -Last 1).FullName; $g
$shot=$false; gc $g | ?{ if($_ -match 'SHOT<'){$shot=$true}; $k=-not $shot; if($_ -match '>SHOT'){$shot=$false}; $k } | ?{ $_ -match $pat } | select -First $max | % {$_.Substring(0,[Math]::Min(230,$_.Length))}