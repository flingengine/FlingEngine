#!/bin/sh
# Runs inside the image from scripts/windows-build/Dockerfile.
# The repo is mounted read only at /src and the build directory at /build.
# Settings come from BUILD_TYPE, JOBS, RUN_TESTS, TARGET and NETWORKING (ON or OFF).
set -eu

export HOME=/tmp/home
# Catch2 lists tests through a temporary file, by default in the read only /src.
# Do not set TMPDIR for this: it crashes Ubuntu's wineserver.
export XDG_RUNTIME_DIR=/tmp/xdg
export WINEPREFIX="$HOME/.wine"
export WINEDEBUG=-all
# Ubuntu keeps wineserver out of PATH
export PATH="/opt/msvc/bin/x64:$PATH:/usr/lib/x86_64-linux-gnu/wine"
mkdir -p "$WINEPREFIX"
mkdir -p -m 700 "$XDG_RUNTIME_DIR"

# Wine ships no debug C runtime: take the DLLs from the toolchain, so that
# Debug executables can start
for dll in /opt/msvc/VC/Redist/MSVC/*/debug_nonredist/x64/*DebugCRT/vcruntime140d.dll \
	"/opt/msvc/Windows Kits/10/bin/"*/x64/ucrt/ucrtbased.dll; do
	[ -f "$dll" ] && WINEPATH="${WINEPATH:+$WINEPATH;}Z:${dll%/*}"
done
export WINEPATH

wine=$(command -v wine64 || command -v wine)
wineserver -p
"$wine" wineboot --init >/dev/null 2>&1

# What CMake and CTest run Windows executables with. Windows programs can take a
# leading / as the start of an option (Catch2 does), so Linux paths are passed
# as paths on Wine's Z: drive.
emulator=/tmp/wine-run
cat >"$emulator" <<WRAPPER
#!/bin/sh
for arg do
	case \$arg in /src/*|/build/*|/tmp/*) arg=Z:\$arg ;; esac
	set -- "\$@" "\$arg"
	shift
done
exec $wine "\$@"
WRAPPER
chmod +x "$emulator"

# Embedded debug info (/Z7): a shared PDB server is unreliable under Wine
common="-G Ninja
	-DCMAKE_SYSTEM_NAME=Windows
	-DCMAKE_SYSTEM_PROCESSOR=AMD64
	-DCMAKE_C_COMPILER=cl
	-DCMAKE_CXX_COMPILER=cl
	-DCMAKE_BUILD_TYPE=$BUILD_TYPE
	-DCMAKE_POLICY_DEFAULT_CMP0141=NEW
	-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded
	-DCMAKE_CROSSCOMPILING_EMULATOR=$emulator"

if [ ! -f /build/catch2/.done ]; then
	echo "== Building Catch2"
	cmake -S /src/external/Catch2 -B /build/catch2-build $common \
		-DCMAKE_INSTALL_PREFIX=/build/catch2 \
		-DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DBUILD_TESTING=OFF
	cmake --build /build/catch2-build --target install --parallel "$JOBS"
	touch /build/catch2/.done
fi

# CMake's InstallRequiredSystemLibraries asks the Windows host where Visual
# Studio is, and fails on Linux. It only matters for packaging, so an empty
# module stands in for it.
mkdir -p /tmp/cmake-stubs
: > /tmp/cmake-stubs/InstallRequiredSystemLibraries.cmake

echo "== Configuring"
cmake -S /src -B /build/fling $common \
	-DCMAKE_MODULE_PATH=/tmp/cmake-stubs \
	-DCatch2_DIR=/build/catch2/lib/cmake/Catch2 \
	-DVulkan_INCLUDE_DIR=/opt/vulkan/include \
	-DVulkan_LIBRARY=/opt/vulkan/lib/vulkan-1.lib \
	-DFLING_GLSLANG_VALIDATOR=/usr/bin/glslangValidator \
	-DENABLE_MULTICORE=OFF \
	-DFLING_WITH_NETWORKING="$NETWORKING"

echo "== Building"
# Keep going after an error, to report as many as possible in one run
cmake --build /build/fling --parallel "$JOBS" ${TARGET:+--target "$TARGET"} -- -k 0

if [ "$RUN_TESTS" = 1 ]; then
	echo "== Testing under Wine"
	ctest --test-dir /build/fling --output-on-failure --no-tests=error --timeout 300
fi

echo "== Windows build OK"
