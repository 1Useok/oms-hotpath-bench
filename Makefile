# oms-hotpath-bench
#   make            모든 벤치를 빌드한다
#   make run        빌드 후 전체 측정을 실행한다 (run_all.sh)
#   make clean      빌드 결과를 지운다
#
# 실행 파일은 프로젝트 폴더 밖(BUILD)에 둔다. WSL에서 /mnt/c 아래는 파일 접근이 느리기 때문이다.

CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2
BUILD    ?= $(HOME)/oms-hotpath-bench-build

BENCHES := 01_order_lookup 02_price_levels 03_allocation 04_struct_layout \
           05_symbol_key 06_parse_format 07_threads 08_end_to_end \
           09_matching 10_gateway
BINS    := $(addprefix $(BUILD)/,$(BENCHES)) $(BUILD)/first_touch_probe

all: $(BINS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%: bench/%.cpp bench/common.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@

# 스레드를 쓰는 벤치만 -pthread를 붙인다
$(BUILD)/07_threads: bench/07_threads.cpp bench/common.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -pthread $< -o $@

$(BUILD)/08_end_to_end: bench/08_end_to_end.cpp bench/common.hpp $(wildcard bench/oms/*.hpp) | $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD)/09_matching: bench/09_matching.cpp bench/common.hpp $(wildcard bench/match/*.hpp) | $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD)/10_gateway: bench/10_gateway.cpp bench/common.hpp $(wildcard bench/gateway/*.hpp) | $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD)/first_touch_probe: tools/first_touch_probe.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@

run: all
	bash run_all.sh

clean:
	rm -rf $(BUILD)

.PHONY: all run clean
