#!/bin/sh
# Build the engine with MSVC under Wine in Docker, to find Windows compile and
# link errors before CI does. Wine is not Windows: CI still has the last word.
#
#   ./scripts/build-windows-local.sh --accept-license   # first run
#   ./scripts/build-windows-local.sh [options]
#
# Builds the working tree, uncommitted changes included, into
# build/windows-msvc<year>-<type>/.
#
# Options:
#   --toolset 2022|2026   Visual Studio compiler (default 2026)
#   --config <type>       Debug or Release (default Debug)
#   --target <name>       Build one CMake target
#   --networking          Build with FLING_WITH_NETWORKING=ON, for a shipping build with NetCore
#   --test                Also run CTest under Wine
#   --jobs <n>            Parallel compile jobs
#   --rebuild-image       Download the toolchain again
#   --accept-license      Accept Microsoft's Build Tools license
#                         (https://go.microsoft.com/fwlink/?LinkId=2086102).
#                         Needed when the image has to be built.

set -eu

die() {
	echo "error: $*" >&2
	exit 1
}

usage() {
	sed -n '2,/^$/s/^# \{0,1\}//p' "$0"
}

toolset=2026
config=Debug
target=
run_tests=0
networking=OFF
jobs=
rebuild=0
accept=0

while [ $# -gt 0 ]; do
	case $1 in
		--toolset|--config|--target|--jobs)
			[ $# -ge 2 ] || die "$1 needs a value"
			case $1 in
				--toolset) toolset=$2 ;;
				--config) config=$2 ;;
				--target) target=$2 ;;
				--jobs) jobs=$2 ;;
			esac
			shift ;;
		--networking) networking=ON ;;
		--test) run_tests=1 ;;
		--rebuild-image) rebuild=1 ;;
		--accept-license) accept=1 ;;
		-h|--help) usage; exit 0 ;;
		*) die "unknown option: $1 (see --help)" ;;
	esac
	shift
done

case $toolset in
	2022) major=17 ;;
	2026) major=18 ;;
	*) die "--toolset must be 2022 or 2026" ;;
esac
case $config in
	Debug|Release) ;;
	*) die "--config must be Debug or Release" ;;
esac

# ---------- Docker ----------
if ! command -v docker >/dev/null 2>&1; then
	cat >&2 <<'MSG'
WARNING: Docker is not installed, so the local Windows build cannot run.
Install it, then run this script again:
  Ubuntu/Debian:  sudo apt-get install docker.io
  Fedora:         sudo dnf install moby-engine
  Arch:           sudo pacman -S docker
  Others:         https://docs.docker.com/engine/install/
Without Docker, CI is the way to check a Windows build.
MSG
	exit 1
fi

if ! docker_error=$(docker info 2>&1 >/dev/null); then
	cat >&2 <<MSG
WARNING: Docker is installed, but this user cannot use it:
$docker_error
If the daemon is stopped:       sudo systemctl start docker
If the error is about rights:   sudo usermod -aG docker "\$USER"   (then log in again;
                                members of this group have root access)
MSG
	exit 1
fi

[ "$(uname -m)" = x86_64 ] || die "this needs an x86_64 machine"

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
context="$root/scripts/windows-build"

[ -f "$root/external/Catch2/CMakeLists.txt" ] ||
	die "submodules are missing: run git submodule update --init --recursive"

# ---------- Image ----------
# The tag changes with the Dockerfile and entrypoint, so an edit rebuilds
hash=$(cat "$context/Dockerfile" "$context/entrypoint.sh" | sha256sum | cut -c1-12)
image="fling-windows-build:msvc$toolset-$hash"

if [ "$rebuild" = 1 ] || ! docker image inspect "$image" >/dev/null 2>&1; then
	[ "$accept" = 1 ] || die "the image must be built, which downloads Microsoft's compiler and SDK.
Read the license (https://go.microsoft.com/fwlink/?LinkId=2086102), then add --accept-license."
	no_cache=
	[ "$rebuild" = 0 ] || no_cache=--no-cache
	echo "== Building $image (several GB to download, only needed once)"
	docker build $no_cache -t "$image" \
		--build-arg MSVC_MAJOR="$major" \
		--build-arg ACCEPT_MSVC_LICENSE=yes \
		"$context"
fi

# ---------- Build ----------
# About 2 GB of memory for each compile job
if [ -z "$jobs" ]; then
	jobs=$(nproc)
	memory_jobs=$(awk '/^MemTotal/ { print int($2 / 2097152) }' /proc/meminfo)
	[ "$memory_jobs" -ge "$jobs" ] || jobs=$memory_jobs
	[ "$jobs" -ge 1 ] || jobs=1
fi

build_dir="$root/build/windows-msvc$toolset-$config"
# The game and tests write Logs/ and Saved/ under the repo root. The source is
# mounted read only, so those two are kept in the build directory. Docker needs
# the mount points to exist.
mkdir -p "$build_dir/Logs" "$build_dir/Saved" "$root/Logs" "$root/Saved"

echo "== MSVC $toolset $config, networking $networking, $jobs jobs, in $build_dir"
docker run --rm --init --network none \
	--user "$(id -u):$(id -g)" \
	-v "$root:/src:ro" \
	-v "$build_dir:/build" \
	-v "$build_dir/Logs:/src/Logs" \
	-v "$build_dir/Saved:/src/Saved" \
	-e BUILD_TYPE="$config" -e JOBS="$jobs" -e RUN_TESTS="$run_tests" -e TARGET="$target" \
	-e NETWORKING="$networking" \
	"$image"
