// PhoneCamVCamTool — registers or removes "PhoneCam Camera (Windows Virtual Camera)"
// using Windows 11's user-mode MFCreateVirtualCamera API (NO kernel driver, NO EV cert).
//
// Usage (Administrator):
//   PhoneCamVCamTool.exe register
//   PhoneCamVCamTool.exe unregister

#include <windows.h>
#include <mfapi.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>
#include <cstdio>
#include <cwchar>

#include "shared_frame_protocol.h"

using Microsoft::WRL::ComPtr;

static int RunRegister(bool enable) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::fwprintf(stderr, L"CoInitializeEx failed: 0x%08lX\n", hr);
        return 1;
    }

    hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) {
        std::fwprintf(stderr, L"MFStartup failed: 0x%08lX\n", hr);
        CoUninitialize();
        return 1;
    }

    ComPtr<IMFVirtualCamera> vcam;
    hr = MFCreateVirtualCamera(
        MFVirtualCameraType_SoftwareCameraSource,
        MFVirtualCameraLifetime_System,
        MFVirtualCameraAccess_AllUsers,
        PHONECAM_VCAM_FRIENDLY_NAME,
        PHONECAM_VCAM_CLSID_STR,
        nullptr,
        0,
        &vcam
    );

    if (FAILED(hr)) {
        std::fwprintf(stderr, L"MFCreateVirtualCamera failed: 0x%08lX\n", hr);
        MFShutdown();
        CoUninitialize();
        return 2;
    }

    if (enable) {
        hr = vcam->Start(nullptr);
        if (FAILED(hr)) {
            std::fwprintf(stderr, L"IMFVirtualCamera::Start failed: 0x%08lX\n", hr);
        } else {
            std::wprintf(L"Registered and started '%s (Windows Virtual Camera)' successfully!\n",
                PHONECAM_VCAM_FRIENDLY_NAME);
        }
    } else {
        hr = vcam->Remove();
        if (FAILED(hr)) {
            std::fwprintf(stderr, L"IMFVirtualCamera::Remove failed: 0x%08lX\n", hr);
        } else {
            std::wprintf(L"Removed '%s' virtual camera successfully.\n", PHONECAM_VCAM_FRIENDLY_NAME);
        }
    }

    MFShutdown();
    CoUninitialize();
    return SUCCEEDED(hr) ? 0 : 3;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::wprintf(L"Usage: PhoneCamVCamTool.exe [register|unregister]\n");
        return 1;
    }
    if (_wcsicmp(argv[1], L"register") == 0) {
        return RunRegister(true);
    }
    if (_wcsicmp(argv[1], L"unregister") == 0) {
        return RunRegister(false);
    }
    std::fwprintf(stderr, L"Unknown command: %s\n", argv[1]);
    return 1;
}
