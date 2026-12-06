ARCH ?= x86_64
TARGET := libdxmt_view_fix.dylib
MINGW32 ?= i686-w64-mingw32-gcc
MINGW32_STRIP ?= i686-w64-mingw32-strip

.PHONY: all d3dcompiler-cache clean

all: $(TARGET)

$(TARGET): dxmt_view_fix.m
	clang -arch $(ARCH) -O2 -Wall -Wextra -dynamiclib -fobjc-arc \
		-framework QuartzCore -framework CoreGraphics -framework Foundation \
		-o $@ $<
	strip -x $@
	codesign -f -s - $@

# Optional 32-bit Windows HLSL -> DXBC disk-cache proxy for d3dcompiler_46.dll
# Requires mingw-w64 (brew install mingw-w64)
d3dcompiler-cache: d3dcompiler_46.dll

d3dcompiler_46.dll: d3dcompiler_cache.c d3dcompiler_46.def
	$(MINGW32) -O2 -shared -Wall -Wextra \
		d3dcompiler_cache.c d3dcompiler_46.def \
		-Wl,--enable-stdcall-fixup,--nxcompat,--dynamicbase,--kill-at \
		-static-libgcc -o $@
	$(MINGW32_STRIP) $@

clean:
	rm -f $(TARGET) d3dcompiler_46.dll
