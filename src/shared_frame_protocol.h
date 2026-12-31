#pragma once

#include <stdint.h>

// Cross-process shared memory protocol between PhoneCam JavaFX sender (Session 1)
// and PhoneCamVirtualCam.dll running inside Windows 11 Frame Server (Session 0).
//
// Global\ prefix is mandatory so a Session 0 system service can open the mapping
// created by the interactive desktop app (with an ACL allowing Authenticated Users /
// Local Service read/write access).

static const wchar_t* PHONECAM_SHMEM_NAME = L"Global\\PhoneCam_VCam_Data_v1";
static const wchar_t* PHONECAM_MUTEX_NAME = L"Global\\PhoneCam_VCam_Mutex_v1";
static const wchar_t* PHONECAM_EVENT_NAME = L"Global\\PhoneCam_VCam_Frame_v1";

static const uint32_t PHONECAM_VCAM_MAGIC   = 0x50435643; // "PCVC"
static const uint32_t PHONECAM_VCAM_VERSION = 1;
static const uint32_t PHONECAM_VCAM_MAX_W   = 1920;
static const uint32_t PHONECAM_VCAM_MAX_H   = 1080;
static const uint32_t PHONECAM_VCAM_MAX_BYTES = PHONECAM_VCAM_MAX_W * PHONECAM_VCAM_MAX_H * 4;

// {8E7B44A1-6C5D-4F3A-9B12-7E5A1D2C3F01}
// Unique COM CLSID for PhoneCam Windows 11 Virtual Camera Media Source.
#ifdef __cplusplus
#include <guiddef.h>
static const GUID CLSID_PhoneCamVirtualCam =
    { 0x8e7b44a1, 0x6c5d, 0x4f3a, { 0x9b, 0x12, 0x7e, 0x5a, 0x1d, 0x2c, 0x3f, 0x01 } };
static const wchar_t* PHONECAM_VCAM_CLSID_STR = L"{8E7B44A1-6C5D-4F3A-9B12-7E5A1D2C3F01}";
static const wchar_t* PHONECAM_VCAM_FRIENDLY_NAME = L"PhoneCam Camera";
#endif

#pragma pack(push, 1)
struct PhoneCamSharedHeader {
    uint32_t magic;        // PHONECAM_VCAM_MAGIC
    uint32_t version;      // PHONECAM_VCAM_VERSION
    uint32_t width;        // Frame width in pixels
    uint32_t height;       // Frame height in pixels
    uint32_t stride;       // Row stride in bytes (width * 4 for BGRA/RGB32)
    uint32_t frameSeq;     // Incremented on every published frame
    uint64_t timestampUs;  // Monotonic timestamp in microseconds
    uint32_t active;       // 1 while PhoneCam is streaming, 0 otherwise
    uint32_t reserved;     // Padding to 36 -> keep header 40 bytes aligned
    // Followed immediately by width * height * 4 top-down BGRA32 bytes.
};
#pragma pack(pop)

static const uint32_t PHONECAM_VCAM_HEADER_SIZE = sizeof(PhoneCamSharedHeader);
static const uint32_t PHONECAM_VCAM_TOTAL_SIZE  = PHONECAM_VCAM_HEADER_SIZE + PHONECAM_VCAM_MAX_BYTES;
