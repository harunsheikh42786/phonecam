#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <strsafe.h>
#include <new>

#include "shared_frame_protocol.h"

extern HRESULT CreatePhoneCamMediaSource(REFIID riid, void** ppv);

static HMODULE g_hModule = nullptr;
static LONG g_dllRefCount = 0;

void DllAddRef() { InterlockedIncrement(&g_dllRefCount); }
void DllRelease() { InterlockedDecrement(&g_dllRefCount); }

class PhoneCamClassFactory final : public IClassFactory {
public:
    PhoneCamClassFactory() : m_refCount(1) { DllAddRef(); }
    ~PhoneCamClassFactory() { DllRelease(); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
    }

    STDMETHODIMP_(ULONG) Release() override {
        ULONG count = static_cast<ULONG>(InterlockedDecrement(&m_refCount));
        if (count == 0) delete this;
        return count;
    }

    STDMETHODIMP CreateInstance(IUnknown* pOuter, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (pOuter) return CLASS_E_NOAGGREGATION;
        return CreatePhoneCamMediaSource(riid, ppv);
    }

    STDMETHODIMP LockServer(BOOL fLock) override {
        if (fLock) DllAddRef();
        else DllRelease();
        return S_OK;
    }

private:
    LONG m_refCount;
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return (g_dllRefCount == 0) ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (clsid != CLSID_PhoneCamVirtualCam) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    auto* factory = new (std::nothrow) PhoneCamClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

static HRESULT SetRegistryValue(HKEY root, const wchar_t* subKey, const wchar_t* name, const wchar_t* value) {
    HKEY hKey = nullptr;
    LONG rc = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_WRITE, nullptr, &hKey, nullptr);
    if (rc != ERROR_SUCCESS) return HRESULT_FROM_WIN32(rc);
    DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    rc = RegSetValueExW(hKey, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value), bytes);
    RegCloseKey(hKey);
    return HRESULT_FROM_WIN32(rc);
}

STDAPI DllRegisterServer() {
    wchar_t modulePath[MAX_PATH] = {};
    if (GetModuleFileNameW(g_hModule, modulePath, MAX_PATH) == 0) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    wchar_t clsidKey[128] = {};
    wchar_t inprocKey[160] = {};
    StringCchPrintfW(clsidKey, ARRAYSIZE(clsidKey), L"SOFTWARE\\Classes\\CLSID\\%s", PHONECAM_VCAM_CLSID_STR);
    StringCchPrintfW(inprocKey, ARRAYSIZE(inprocKey), L"%s\\InprocServer32", clsidKey);

    HRESULT hr = SetRegistryValue(HKEY_LOCAL_MACHINE, clsidKey, nullptr, PHONECAM_VCAM_FRIENDLY_NAME);
    if (FAILED(hr)) return hr;
    hr = SetRegistryValue(HKEY_LOCAL_MACHINE, inprocKey, nullptr, modulePath);
    if (FAILED(hr)) return hr;
    hr = SetRegistryValue(HKEY_LOCAL_MACHINE, inprocKey, L"ThreadingModel", L"Both");
    return hr;
}

STDAPI DllUnregisterServer() {
    wchar_t clsidKey[128] = {};
    StringCchPrintfW(clsidKey, ARRAYSIZE(clsidKey), L"SOFTWARE\\Classes\\CLSID\\%s", PHONECAM_VCAM_CLSID_STR);
    LONG rc = RegDeleteTreeW(HKEY_LOCAL_MACHINE, clsidKey);
    if (rc == ERROR_FILE_NOT_FOUND) return S_OK;
    return HRESULT_FROM_WIN32(rc);
}
