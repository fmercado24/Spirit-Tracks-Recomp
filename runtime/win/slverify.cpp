// NVIDIA's signature check of Streamline's DLLs (Windows), in its own file: the SDK's
// sl_security.h defines UNICODE and non-inline functions.
//
// sl_security.h checks the file's Windows signature and then NVIDIA's own, the secondary
// one, through WINTRUST_DATA::pSignatureSettings: a Windows 8 addition that MinGW's
// wintrust.h does not have yet. Here it is, as the Windows SDK lays it out (one pointer
// after dwUIContext), and the SDK's check uses it.
#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <cstddef>

#ifndef WSS_VERIFY_SPECIFIC
#define WSS_VERIFY_SPECIFIC 0x00000001
#define WSS_GET_SECONDARY_SIG_COUNT 0x00000002
typedef struct WINTRUST_SIGNATURE_SETTINGS_ {
    DWORD cbStruct;
    DWORD dwIndex;
    DWORD dwFlags;
    DWORD cSecondarySigs;
    DWORD dwVerifiedSigIndex;
    PCERT_STRONG_SIGN_PARA pCryptoPolicy;
} WINTRUST_SIGNATURE_SETTINGS, *PWINTRUST_SIGNATURE_SETTINGS;

struct WintrustDataWin8 : WINTRUST_DATA {
    WINTRUST_SIGNATURE_SETTINGS *pSignatureSettings;
};
static_assert(offsetof(WINTRUST_DATA, dwUIContext) == 76 && offsetof(WintrustDataWin8, pSignatureSettings) == 80 &&
                  sizeof(WintrustDataWin8) == 88,
              "WINTRUST_DATA as in the Windows SDK (x64)");
#define WINTRUST_DATA WintrustDataWin8   // only for sl_security.h below
#endif

#include "sl_security.h"

namespace rt {

// Windows' certificate (WinVerifyTrust) and NVIDIA's own on the file. Full path only.
bool sl_verify_signature(const wchar_t *path) { return sl::security::verifyEmbeddedSignature(path); }

}  // namespace rt
