CXX ?= g++
CPPFLAGS := -Iinclude
CXXFLAGS := -std=c++20 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror
DEBUG_FLAGS := -O0 -g3
RELEASE_FLAGS := -O2 -DNDEBUG
BUILD := build
LIB_SOURCES := $(filter-out src/main.cc,$(wildcard src/*.cc))
LIB_OBJECTS := $(patsubst src/%.cc,$(BUILD)/%.o,$(LIB_SOURCES))

.PHONY: all release test sanitize clean

all: CXXFLAGS += $(DEBUG_FLAGS)
all: $(BUILD)/breakwater $(BUILD)/breakwater_tests

release: CXXFLAGS += $(RELEASE_FLAGS)
release: $(BUILD)/breakwater $(BUILD)/breakwater_tests

test: $(BUILD)/breakwater_tests
	./$(BUILD)/breakwater_tests

sanitize:
	mkdir -p $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(DEBUG_FLAGS) \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		tests/unit_tests.cc $(LIB_SOURCES) -o $(BUILD)/breakwater_tests_sanitize
	./$(BUILD)/breakwater_tests_sanitize

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.cc | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD)/breakwater: src/main.cc $(LIB_OBJECTS) | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $^ -o $@

$(BUILD)/breakwater_tests: tests/unit_tests.cc $(LIB_OBJECTS) | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $^ -o $@

clean:
	rm -rf $(BUILD) out
