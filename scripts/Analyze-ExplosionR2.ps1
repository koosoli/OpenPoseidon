# Reads a Capture-ExplosionR2.ps1 output folder: GPU ms per pass per sequence, and PSNR old vs new of the pinned frames.
param([string]$Dir, [string]$Regions='25,89,90,91,70,71,72,73,74,75,76', [int[]]$Keep=@(15,40,75,120,149))
$ErrorActionPreference='Stop'
$ids=@($Regions -split ',' | ForEach-Object {[int]$_})
$names=@{70='cpuEarly';71='cpuShadow';72='cpuMain';73='cpuTail';74='cpuSky';75='cpuDraw';76='cpuPost';25='total';89='sim';90='march';91='smoke';42='shadow0';43='shadow1';44='shadow2';45='shadow3';77='localShadow';51='opsPostWater';41='colourSeg'}
$rows=@(Select-String -LiteralPath (Join-Path $Dir 'stderr.txt') -Pattern '^GPU_TRACE t=(\d+) total=([-0-9.]+) (.*)$' | ForEach-Object {
  $g=$_.Matches[0].Groups; $o=[ordered]@{t=[double]$g[1].Value}
  $vals=@{}; foreach ($m in [regex]::Matches($g[3].Value,'(\d+)=([-0-9.]+)')) { $vals[[int]$m.Groups[1].Value]=[double]$m.Groups[2].Value }
  foreach ($id in $ids) { $o[$names[$id]]=$(if ($id -eq 25) {[double]$g[2].Value} else {$vals[$id]}) }
  [pscustomobject]$o })
# sequences: fire present (sim or march ran) with gaps under 4 s
$seq=@(); $cur=$null; $last=-1e9
foreach ($r in $rows) {
  if ($r.sim -ge 0 -or $r.march -ge 0) {
    if ($null -eq $cur -or $r.t - $last -gt 4000) { $cur=[System.Collections.ArrayList]@(); $seq+=,$cur; $t0=$r.t }
    $last=$r.t; [void]$cur.Add($r)
  }
}
$labels=@(); foreach ($pn in 'near','far') { foreach ($an in 'old','new','new2','old2') { $labels+="$an/$pn" } }
# the pre/post rows of a sequence: frames from 1 s before its first fire row to 10 s after, so the burst window is whole
function Stat($rs,$k) { $v=@($rs | ForEach-Object {$_.$k}); $pos=@($v | Where-Object {$_ -ge 0}); $n=[math]::Max(1,$v.Count)
  $s=@($pos | Sort-Object); $p95=$(if ($s.Count) {$s[[int][math]::Floor($s.Count*0.95)]} else {-1}); $mx=$(if ($s.Count) {$s[-1]} else {-1})
  [pscustomobject]@{mean=[math]::Round((($pos | Measure-Object -Sum).Sum)/$n,3);p95=[math]::Round($p95,3);max=[math]::Round($mx,3)} }
$summary=@()
for ($i=0; $i -lt $seq.Count; $i++) {
  $s=$seq[$i]; $t0=$s[0].t; $w=@($rows | Where-Object {$_.t -ge $t0 -and $_.t -lt $t0+10000})
  $lab=$(if ($i -lt $labels.Count) {$labels[$i]} else {"seq$i"})
  $line=[ordered]@{sequence=$lab;frames=$w.Count}
  foreach ($id in $ids) { $st=Stat $w $names[$id]; $line[$names[$id]+'_mean']=$st.mean; $line[$names[$id]+'_p95']=$st.p95; $line[$names[$id]+'_max']=$st.max }
  $summary+=[pscustomobject]$line
}
"sequences found: $($seq.Count) (expected 8)" | Tee-Object (Join-Path $Dir 'summary.txt')
$summary | Format-Table sequence,frames,total_mean,total_p95,total_max,sim_mean,sim_p95,sim_max,cpuMain_mean,cpuMain_p95,cpuDraw_mean,cpuDraw_p95,cpuEarly_mean -AutoSize | Out-String -Width 250 | Tee-Object -Append (Join-Path $Dir 'summary.txt')
$summary | Export-Csv (Join-Path $Dir 'summary.csv') -NoTypeInformation
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging;
public static class Psnr {
  static byte[] Load(string p, out int w, out int h) { using (var b = new Bitmap(p)) { w=b.Width; h=b.Height;
    var d = b.LockBits(new Rectangle(0,0,w,h), ImageLockMode.ReadOnly, PixelFormat.Format24bppRgb);
    var a = new byte[d.Stride*h]; System.Runtime.InteropServices.Marshal.Copy(d.Scan0, a, 0, a.Length); int st=d.Stride; b.UnlockBits(d);
    var o = new byte[w*h*3]; for (int y=0;y<h;y++) Array.Copy(a, y*st, o, y*w*3, w*3); return o; } }
  public static double Diff(string pa, string pb, bool crop, out double bad8) { int w,h; var a=Load(pa,out w,out h); int w2,h2; var b=Load(pb,out w2,out h2);
    int x0=crop?w/4:0, x1=crop?w*3/4:w, y0=crop?h/4:0, y1=crop?h*3/4:h; double se=0; long n=0, bad=0;
    for (int y=y0;y<y1;y++) for (int x=x0;x<x1;x++) { int i=(y*w+x)*3; int mx=0; for (int c=0;c<3;c++){ int d=a[i+c]-b[i+c]; se+=d*d; if (Math.Abs(d)>mx) mx=Math.Abs(d);} n+=3; if (mx>8) bad++; }
    bad8 = bad/(double)((x1-x0)*(y1-y0)); if (se==0) return 99.0; return 10.0*Math.Log10(255.0*255.0/(se/n)); }
}
'@
$res=@()
foreach ($pn in 'near','far') {
  $fa=@(Get-ChildItem $Dir -Filter "old_${pn}_pin_*.png" | Sort-Object Name)
  foreach ($f in $fa) {
    $g=Join-Path $Dir ($f.Name -replace '^old_','new_')
    if (!(Test-Path $g)) { continue }
    $b1=0.0; $b2=0.0
    $full=[Psnr]::Diff($f.FullName,$g,$false,[ref]$b1); $crop=[Psnr]::Diff($f.FullName,$g,$true,[ref]$b2)
    $idx=[int](($f.BaseName -split '_')[-1])
    $res+=[pscustomobject]@{pose=$pn;frame=$idx;psnr_full=[math]::Round($full,2);psnr_crop=[math]::Round($crop,2);px_over8_crop=[math]::Round($b2*100,3)}
  }
}
$res | Export-Csv (Join-Path $Dir 'psnr.csv') -NoTypeInformation
foreach ($pn in 'near','far') {
  $r=@($res | Where-Object {$_.pose -eq $pn}); if ($r.Count) {
    $mn=($r | Measure-Object psnr_full -Minimum).Minimum; $mc=($r | Measure-Object psnr_crop -Minimum).Minimum
    "PSNR $pn : $($r.Count) frame pairs, min full $mn dB, min crop $mc dB" | Tee-Object -Append (Join-Path $Dir 'summary.txt') }
}
# keep a few pinned frames of each arm as the pictures, drop the rest
foreach ($f in Get-ChildItem $Dir -Filter '*_pin_*.png') { $idx=[int](($f.BaseName -split '_')[-1]); if ($Keep -notcontains $idx) { Remove-Item $f.FullName } }
Get-ChildItem $Dir -Filter '*_pin_*.bmp' | Remove-Item -ErrorAction SilentlyContinue
Get-ChildItem $Dir -Filter *.png | ForEach-Object { Write-Host $_.FullName }
