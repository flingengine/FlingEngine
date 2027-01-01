#pragma once

#include "FlingIntegers.h"

#include <span>

namespace Fling
{
    /**
     * Fills t_Out with random bytes from the OS, which nobody can guess. For keys only: a simulation uses SimRandom.
     *
     * @return False when the OS has none. Do not use t_Out then.
     */
    bool FillOsRandom(std::span<uint8> t_Out);
} // namespace Fling
