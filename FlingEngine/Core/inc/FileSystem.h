#pragma once

#include "CoreAPI.h"
#include "Strings/String.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace Fling
{
    /**
     * Read a whole file. Any thread.
     *
     * @param t_Path    The file (UTF-8)
     * @return The bytes of the file. Empty optional when it is missing, is not a file, or cannot be read
     */
    CORE_API std::optional<std::vector<std::byte>> ReadFileBytes(StringView t_Path);
} // namespace Fling
