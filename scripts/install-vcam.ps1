# Run as Administrator to install "PhoneCam Camera (Windows Virtual Camera)" into ALL Windows 11 apps:
# WhatsApp Desktop, Windows Camera, Google Meet (zero flags!), Zoom, Teams, Discord, OBS.
$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    throw "Please run this script in PowerShell as Administrator."
}

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$InstallDir = "C:\Program Files\PhoneCam\vcam"
New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null

# Unblock files downloaded from GitHub Actions so Windows Frame Server can load the DLL.
Get-ChildItem $ScriptDir -Include "*.dll","*.exe" -Recurse | Unblock-File -ErrorAction SilentlyContinue

Copy-Item (Join-Path $ScriptDir "PhoneCamVirtualCam.dll") -Destination $InstallDir -Force
Copy-Item (Join-Path $ScriptDir "PhoneCamVCamTool.exe") -Destination $InstallDir -Force

# Ensure Windows Frame Server (LOCAL SERVICE) can read and execute the DLL.
& icacls.exe $InstallDir /grant "*S-1-5-19:(OI)(CI)(RX)" /Q | Out-Null

# Ensure diagnostic log directory exists and is writable by LOCAL SERVICE.
$LogDir = "C:\ProgramData\PhoneCam"
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
& icacls.exe $LogDir /grant "*S-1-5-19:(OI)(CI)(M)" /grant "*S-1-5-11:(OI)(CI)(M)" /Q | Out-Null

# 1. Register COM class under HKLM (wait properly since regsvr32 is a GUI subsystem exe)
$dllPath = Join-Path $InstallDir "PhoneCamVirtualCam.dll"
$regProc = Start-Process -FilePath "regsvr32.exe" -ArgumentList "/s", "`"$dllPath`"" -Wait -PassThru
if ($regProc.ExitCode -ne 0) {
    throw "regsvr32 failed with exit code $($regProc.ExitCode)"
}

# 2. Register Windows 11 Virtual Camera via MFCreateVirtualCamera
$toolPath = Join-Path $InstallDir "PhoneCamVCamTool.exe"
& $toolPath register
if ($LASTEXITCODE -ne 0) {
    throw "PhoneCamVCamTool register failed with exit code $LASTEXITCODE"
}

Write-Host ""
Write-Host "SUCCESS! 'PhoneCam Camera (Windows Virtual Camera)' is now installed system-wide."
Write-Host "Open WhatsApp Desktop, Windows Camera, Google Meet, Zoom, or Teams to select it!"
