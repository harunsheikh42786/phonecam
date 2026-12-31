# Run as Administrator to cleanly remove "PhoneCam Camera (Windows Virtual Camera)".
$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    throw "Please run this script in PowerShell as Administrator."
}

$InstallDir = "C:\Program Files\PhoneCam\vcam"
$toolPath = Join-Path $InstallDir "PhoneCamVCamTool.exe"
$dllPath = Join-Path $InstallDir "PhoneCamVirtualCam.dll"

if (Test-Path $toolPath) {
    & $toolPath unregister
}
if (Test-Path $dllPath) {
    & regsvr32.exe /u /s $dllPath
}
Write-Host "PhoneCam Windows Virtual Camera removed."
