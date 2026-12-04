CXX := $(shell command -v g++-16 2>/dev/null || command -v c++)
CXXFLAGS ?= -O3 -std=c++20 -Wall -Wextra -Wpedantic -Wconversion $(shell pkg-config --cflags libbrotlidec libbrotlienc 2>/dev/null)
LDLIBS ?= $(shell pkg-config --libs libbrotlidec libbrotlienc 2>/dev/null)

BIN := build/csg0

$(BIN): csg0.cpp
	mkdir -p build
	$(CXX) $(CXXFLAGS) csg0.cpp -o $(BIN) $(LDLIBS)

clean:
	rm -rf build

test: $(BIN)
	python3 test_csg0.py --binary $(BIN)
