#include "FileSystem.h"

#include <filesystem>
#include <fstream>
#include <system_error>

namespace Fling
{
    std::optional<std::vector<std::byte>> ReadFileBytes(const StringView t_Path)
    {
        const std::filesystem::path Path = PathFromUtf8(t_Path);

        // An ifstream opens a folder on Linux, so ask first
        std::error_code Error;
        if (!std::filesystem::is_regular_file(Path, Error) || Error)
        {
            return std::nullopt;
        }

        std::ifstream File(Path, std::ios::ate | std::ios::binary);
        if (!File)
        {
            return std::nullopt;
        }
        const std::streamoff Size = File.tellg();
        if (Size < 0)
        {
            return std::nullopt;
        }

        std::vector<std::byte> Bytes(static_cast<size_t>(Size));
        File.seekg(0);
        if (Size > 0 && !File.read(reinterpret_cast<char*>(Bytes.data()), Size))
        {
            return std::nullopt;
        }
        return Bytes;
    }
} // namespace Fling
