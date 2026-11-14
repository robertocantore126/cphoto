# Makes cphoto's adjustment fixtures with Photoshop over COM: E:\ps-adjust\out\<kind>.psd.
# Usage: make.ps1 [-Only name] [-Source image]
param([string]$Only = '', [string]$Source = 'E:/ps-objsel/girl2.png')
$ErrorActionPreference = 'Stop'
$out = 'E:/ps-adjust/out'
New-Item -ItemType Directory -Force $out | Out-Null
$ps = New-Object -ComObject Photoshop.Application
$ps.DisplayDialogs = 3
$lib = '$.evalFile(new File("E:/ps-adjust/adj.jsx"));'
$kinds = 'invert','posterize','threshold','levels','curves','huesat','colorize','balance','brightness','exposure','vibrance','blackwhite','photofilter','mixer','selective','gradmap'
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
