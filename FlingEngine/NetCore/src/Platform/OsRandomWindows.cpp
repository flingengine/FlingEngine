#include "Platform.h"

#if FLING_WINDOWS

#include "OsRandom.h"

// Not alphabetical: windows.h must come before bcrypt.h
// clang-format off
#include <windows.h>
#include <bcrypt.h>
// clang-format on

namespace Fling
{
    bool FillOsRandom(const std::span<uint8> t_Out)
    {
        const NTSTATUS Status =
            BCryptGenRandom(nullptr, t_Out.data(), static_cast<ULONG>(t_Out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        return Status >= 0;
    }
} // namespace Fling

#endif // FLING_WINDOWS
