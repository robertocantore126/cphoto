# Flattens a document with Photoshop over COM: the oracle for the PSB gate (tools/ps-adjust/flatten.jsx).
# Usage: flatten.ps1 -Source E:\file.psb -Out E:\ps-psb\file-flat.psd
param([Parameter(Mandatory = $true)][string]$Source, [Parameter(Mandatory = $true)][string]$Out)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force (Split-Path -Parent $Out) | Out-Null
$ps = New-Object -ComObject Photoshop.Application
$ps.DisplayDialogs = 3
$lib = '$.evalFile(new File("C:/Users/39389/Documents/XuanZhi9/cphoto/tools/ps-adjust/flatten.jsx"));'
$s = $Source -replace '\\', '/'
$o = $Out -replace '\\', '/'
Write-Output ($ps.DoJavaScript("$lib run('$s', '$o');"))
