# Makes cphoto's layer-effect fixtures with Photoshop over COM: E:\ps-fx\out\<kind>.psd.
# Usage: make-fx.ps1 [-Only name] [-Source image]
param([string]$Only = '', [string]$Source = 'E:/ps-objsel/girl2.png')
$ErrorActionPreference = 'Stop'
$out = 'E:/ps-fx/out'
New-Item -ItemType Directory -Force $out | Out-Null
$ps = New-Object -ComObject Photoshop.Application
$ps.DisplayDialogs = 3
$lib = '$.evalFile(new File("C:/Users/39389/Documents/XuanZhi9/cphoto/tools/ps-adjust/fx.jsx"));'
$kinds = 'shadow','innershadow','glow','innerglow','overlay','stroke','satin','bevel','emboss','bevel-rot','emboss-rot','bevel-chisel','bevel-chisel-soft','bevel-chisel-rot'
if ($Only) { $kinds = @($Only) }
foreach ($k in $kinds) {
    try {
        $r = $ps.DoJavaScript("$lib run('$k', '$Source', '$out');")
        Write-Output "$k $r"
    } catch {
        Write-Output "$k FAILED: $($_.Exception.Message)"
        try { $ps.DoJavaScript('while (app.documents.length) app.activeDocument.close(SaveOptions.DONOTSAVECHANGES); "x"') | Out-Null } catch {}
    }
}
