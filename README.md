# PhoneCam Windows 11 Native Virtual Camera (`phonecam-vcam`)

Builds **`PhoneCam Camera (Windows Virtual Camera)`** using Microsoft's **user-mode**
`MFCreateVirtualCamera` API (`mfsensorgroup.dll`, Windows 11 Build 22000+):

- **NO kernel driver (`.sys`)**
- **NO Windows Test Signing Mode**
- **NO EV certificate required for local use**
- **Works in EVERY Windows 11 app:** WhatsApp Desktop, Windows Camera, Google Meet (zero Chrome flags!), Zoom, Microsoft Teams, Discord, Chrome, Edge, and OBS Studio.

## Build in the Cloud (ZERO GB on Your PC via GitHub Actions)
1. Create a new GitHub repo (public or private), e.g. `phonecam-vcam`.
2. Push this entire folder (`phonecam-vcam/`) to GitHub:
   ```powershell
   Set-Location "E:\Learning\PC Camera\phonecam-vcam"
   git init
   git add .
   git commit -m "Initial Windows 11 MFCreateVirtualCamera project"
   git branch -M main
   git remote add origin https://github.com/<your-username>/phonecam-vcam.git
   git push -u origin main
   ```
3. Open **GitHub → Actions → Build Windows 11 Virtual Camera** (takes ~1 minute on `windows-latest`).
4. Download the artifact **`PhoneCam-Win11-VirtualCam`** and extract it.

## Install Once (Administrator PowerShell)
```powershell
powershell -ExecutionPolicy Bypass -File .\install-vcam.ps1
```
Copies `PhoneCamVirtualCam.dll` & `PhoneCamVCamTool.exe` to `C:\Program Files\PhoneCam\vcam\`, unblocks files, registers COM under `HKLM`, and registers **`PhoneCam Camera (Windows Virtual Camera)`** via `MFCreateVirtualCamera`.

## Uninstall
```powershell
powershell -ExecutionPolicy Bypass -File .\uninstall-vcam.ps1
```
