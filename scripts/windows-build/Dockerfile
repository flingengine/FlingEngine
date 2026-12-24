# MSVC under Wine, to check Windows builds on Linux before CI does.
# Built and run by scripts/build-windows-local.sh.
#
# The image holds Microsoft's compiler and Windows SDK. Their license does not
# allow redistribution: do not push this image to a registry.

FROM ubuntu:26.04

ARG MSVC_MAJOR=18
ARG ACCEPT_MSVC_LICENSE=no
ARG MSVC_WINE_COMMIT=38ecd7f1e1d8a0d247e68e1c35499ae089b4fe02
ARG VULKAN_HEADERS_TAG=vulkan-sdk-1.4.357.0

RUN apt-get update -qq \
	&& DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		ca-certificates git python3 msitools wine wine64 winbind \
		cmake ninja-build glslang-tools \
	&& rm -rf /var/lib/apt/lists/*

RUN test "$ACCEPT_MSVC_LICENSE" = yes \
	|| { echo "Build with --build-arg ACCEPT_MSVC_LICENSE=yes to accept Microsoft's license" >&2; exit 1; }

# Compiler and SDK (https://github.com/mstorsjo/msvc-wine)
RUN git clone --quiet https://github.com/mstorsjo/msvc-wine /tmp/msvc-wine \
	&& cd /tmp/msvc-wine \
	&& git checkout --quiet "$MSVC_WINE_COMMIT" \
	&& PYTHONUNBUFFERED=1 ./vsdownload.py --accept-license --major "$MSVC_MAJOR" \
		--architecture x64 --dest /opt/msvc \
	&& ./install.sh /opt/msvc \
	&& rm -rf /tmp/msvc-wine

# The Vulkan SDK part that the build needs: headers, and an import library to
# satisfy find_package(Vulkan). The engine loads Vulkan at run time and links
# nothing from it, so the library is empty.
RUN git clone --quiet --depth 1 --branch "$VULKAN_HEADERS_TAG" \
		https://github.com/KhronosGroup/Vulkan-Headers /tmp/vulkan-headers \
	&& mkdir -p /opt/vulkan/lib \
	&& cp -r /tmp/vulkan-headers/include /opt/vulkan/include \
	&& rm -rf /tmp/vulkan-headers \
	&& printf 'LIBRARY vulkan-1.dll\nEXPORTS\n' > /opt/vulkan/lib/vulkan-1.def \
	&& /opt/msvc/bin/x64/lib /nologo /machine:x64 \
		'/def:Z:\opt\vulkan\lib\vulkan-1.def' '/out:Z:\opt\vulkan\lib\vulkan-1.lib' \
	&& test -f /opt/vulkan/lib/vulkan-1.lib

COPY entrypoint.sh /usr/local/bin/fling-windows-build
RUN sed -i 's/\r$//' /usr/local/bin/fling-windows-build \
	&& chmod +x /usr/local/bin/fling-windows-build

ENTRYPOINT [ "fling-windows-build" ]
