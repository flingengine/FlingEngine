#include "Platform.h"

#if FLING_LINUX

#include "OsRandom.h"

#include <cerrno>
#include <sys/random.h>

namespace Fling
{
    bool FillOsRandom(std::span<uint8> t_Out)
    {
        while (!t_Out.empty())
        {
            const ssize_t Count = getrandom(t_Out.data(), t_Out.size(), 0);
            if (Count > 0)
            {
                t_Out = t_Out.subspan(static_cast<std::size_t>(Count));
            }
            else if (Count == 0 || errno != EINTR)
            {
                return false;
            }
        }
        return true;
    }
} // namespace Fling

#endif // FLING_LINUX
