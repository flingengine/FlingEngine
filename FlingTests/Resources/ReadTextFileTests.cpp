#include "FlingPaths.h"
#include "ShaderInterface.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>

TEST_CASE("ReadTextFile fails for a folder", "[resources]")
{
    // On Linux a folder opens as a file, and the first read of it throws
    Fling::String Text;
    Fling::String Error;
    bool bRead = true;
    CHECK_NOTHROW(bRead = Fling::ReadTextFile(Fling::FlingPaths::EngineAssetsDir(), Text, Error));
    CHECK_FALSE(bRead);
    CHECK_FALSE(Error.empty());
}
