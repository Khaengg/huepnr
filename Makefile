# Plain make build, for machines without CMake:  make -j
CXX      ?= g++
CXXFLAGS ?= -O2 -g1
TCL_INC  ?= $(firstword $(wildcard /usr/include/tcl8.6 /usr/include/tcl /usr/local/include /opt/homebrew/opt/tcl-tk/include /usr/include))
TCL_LIB  ?= -ltcl8.6
BUILD    ?= build
SRCS     := $(shell find src -name '*.cpp')
OBJS     := $(SRCS:%.cpp=$(BUILD)/%.o)
FLAGS    := -std=c++17 -Wall -Wextra -Isrc -I$(TCL_INC) -MMD -MP

$(BUILD)/huepnr: $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJS) $(LDFLAGS) $(TCL_LIB) -lpthread

$(BUILD)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(FLAGS) $(CXXFLAGS) -c $< -o $@

test: $(BUILD)/huepnr
	./test/run.sh $(BUILD)/huepnr

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d)
.PHONY: test clean
