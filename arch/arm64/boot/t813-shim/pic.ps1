param($f='D:\ios-port\logs\ip15.png',[int]$w=96,[int]$h=36)
# a picture as text (brightness) and its commonest colours
Add-Type -AssemblyName System.Drawing
$i=New-Object Drawing.Bitmap $f; "$($i.Width)x$($i.Height)"; $s=' .:-=+*#%@'; $c=@{}
for($y=0;$y -lt $h;$y++){ $l=''; for($x=0;$x -lt $w;$x++){ $m=0; foreach($dx in .2,.5,.8){ foreach($dy in .2,.5,.8){ $p=$i.GetPixel([int](($x+$dx)*$i.Width/$w),[int](($y+$dy)*$i.Height/$h)); $m+=($p.R+$p.G+$p.B)/27 } }; $k="$($p.R -shr 4),$($p.G -shr 4),$($p.B -shr 4)"; $c[$k]++; $l+=$s[[int][Math]::Min(9,$m/25.6)] }; $l.TrimEnd() }
($c.GetEnumerator()|sort Value -Desc|select -First 8|%{"$($_.Key)=$($_.Value)"}) -join '  '
