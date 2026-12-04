CXX := $(shell command -v g++-16 2>/dev/null || command -v g++ 2>/dev/null || command -v c++)
CC  := $(shell command -v gcc-16 2>/dev/null || command -v gcc 2>/dev/null || command -v cc)

UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)

ifeq ($(UNAME_M),x86_64)
  ARCH_FLAGS ?= -march=native
else
  ARCH_FLAGS ?= -mcpu=native
endif

CXXFLAGS := -O3 -std=c++20 $(ARCH_FLAGS) -flto -Wall -Wextra -pthread
LIBFLAGS := -O3 -std=c++20 $(ARCH_FLAGS) -fPIC -fvisibility=hidden -Wall -Wextra -pthread
SANFLAGS := -O2 -g -std=c++20 $(ARCH_FLAGS) -Wall -Wextra -pthread -fsanitize=address,undefined
LIBS := $(shell pkg-config --cflags --libs libbrotlienc libbrotlidec libzstd liblz4 libdeflate 2>/dev/null)

ifeq ($(UNAME_S),Darwin)
  SHLIB := build/libvelo.dylib
  SHFLAGS := -dynamiclib -Wl,-install_name,@rpath/libvelo.dylib
  RPATH_FLAG := -Wl,-rpath,@executable_path
else
  SHLIB := build/libvelo.so
  SHFLAGS := -shared -pthread
  RPATH_FLAG := -Wl,-rpath,'$$ORIGIN'
endif

all: build/test_velo build/test_capi build/bench_full $(SHLIB) build/libvelo.a

build:
	mkdir -p build

build/velo.o: velo.cpp velo.hpp velo_huff.hpp velo_web_dicts.hpp | build
	$(CXX) $(LIBFLAGS) -c velo.cpp -o $@

build/libvelo.o: libvelo.cpp libvelo.h velo.hpp | build
	$(CXX) $(LIBFLAGS) -DVELO_BUILDING_SHARED -c libvelo.cpp -o $@

$(SHLIB): build/velo.o build/libvelo.o | build
	$(CXX) $(SHFLAGS) build/velo.o build/libvelo.o -o $@

build/libvelo.a: build/velo.o build/libvelo.o | build
	ar rcs $@ build/velo.o build/libvelo.o

build/test_capi: test_capi.c libvelo.h $(SHLIB) | build
	$(CC) -O2 -std=c99 -Wall -Wextra -Werror test_capi.c -Lbuild -lvelo $(RPATH_FLAG) -o $@

build/test_velo: velo.cpp test_velo.cpp velo.hpp velo_huff.hpp velo_web_dicts.hpp | build
	$(CXX) $(SANFLAGS) velo.cpp test_velo.cpp -o $@

build/bench_full: velo.cpp bench_full.cpp velo.hpp velo_huff.hpp velo_web_dicts.hpp | build
	$(CXX) $(CXXFLAGS) velo.cpp bench_full.cpp -o $@ $(LIBS)

build/train_dicts: train_dicts.cpp | build
	$(CXX) -O3 -std=c++20 $(ARCH_FLAGS) train_dicts.cpp -o $@

test: build/test_velo build/test_capi
	./build/test_velo
	./build/test_capi

bench: build/bench_full
	./build/bench_full /tmp/velo-web-corpus

clean:
	rm -rf build

.PHONY: all test bench clean
