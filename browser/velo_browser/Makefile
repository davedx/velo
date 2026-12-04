BROTLI_INC := $(shell pkg-config --cflags-only-I libbrotlidec)
BROTLI_LIB := $(shell pkg-config --libs-only-L libbrotlidec)
BROTLI_DIR := $(shell pkg-config --libs-only-L libbrotlidec | sed 's/-L//')
VELO_DIR   := $(abspath ../../velo/build)

all: build/VeloBrowser

build:
	mkdir -p build

build/VeloBrowser: VeloBrowser.swift bridge.h $(VELO_DIR)/libvelo.dylib | build
	swiftc -O \
		-import-objc-header bridge.h \
		-I $(abspath ../../velo) $(BROTLI_INC) \
		-L $(VELO_DIR) $(BROTLI_LIB) \
		-lvelo -lbrotlidec \
		-Xlinker -rpath -Xlinker $(VELO_DIR) \
		-Xlinker -rpath -Xlinker $(BROTLI_DIR) \
		-framework AppKit -framework WebKit -framework CryptoKit \
		VeloBrowser.swift -o $@

clean:
	rm -rf build

.PHONY: all clean
