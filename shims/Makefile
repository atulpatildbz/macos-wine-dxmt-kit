ARCH ?= x86_64
TARGET := libdxmt_view_fix.dylib

.PHONY: all clean

all: $(TARGET)

$(TARGET): dxmt_view_fix.m
	clang -arch $(ARCH) -O2 -Wall -Wextra -dynamiclib -fobjc-arc \
		-framework AppKit -framework QuartzCore -framework Foundation \
		-o $@ $<
	strip -x $@
	codesign -f -s - $@

clean:
	rm -f $(TARGET)
