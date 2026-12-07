MPICXX ?= mpicxx
CXXFLAGS ?= -O3 -std=c++17 -Wall -Wextra -Wpedantic
CLOCK_CALIBRATION ?= node
ifeq ($(CLOCK_CALIBRATION),node)
CALIBRATION_CPPFLAGS = -DCHRONOCOMM_CLOCK_PER_CONNECTION=0
else ifeq ($(CLOCK_CALIBRATION),connection)
CALIBRATION_CPPFLAGS = -DCHRONOCOMM_CLOCK_PER_CONNECTION=1
else
$(error CLOCK_CALIBRATION must be node or connection)
endif

.clock-calibration: FORCE
	@if test "$(CLOCK_CALIBRATION)" != "$$(cat $@ 2>/dev/null)"; then echo "$(CLOCK_CALIBRATION)" > $@; fi

LDFLAGS ?=

COMMON_SOURCES = src/chronocomm_util.cpp
HEADERS = src/chronocomm_util.hpp src/moment.hpp src/timeline.hpp src/clock_calibration.hpp .clock-calibration

all: chronocomm

chronocomm: src/chronocomm.cpp $(COMMON_SOURCES) $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CALIBRATION_CPPFLAGS) $(CXXFLAGS) $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

test_traffic: tests/test_traffic.cpp $(COMMON_SOURCES) $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CALIBRATION_CPPFLAGS) $(CXXFLAGS) -Isrc $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

test_timeline: tests/test_timeline.cpp $(COMMON_SOURCES) src/chronocomm.cpp $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CALIBRATION_CPPFLAGS) $(CXXFLAGS) -Isrc tests/test_timeline.cpp $(COMMON_SOURCES) -o $@ $(LDFLAGS) $(LDLIBS)

test_chronocomm_mpi: tests/test_chronocomm_mpi.cpp $(COMMON_SOURCES) src/chronocomm.cpp $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CALIBRATION_CPPFLAGS) $(CXXFLAGS) -Isrc tests/test_chronocomm_mpi.cpp $(COMMON_SOURCES) -o $@ $(LDFLAGS) $(LDLIBS)

test_clock_calibration_mpi: tests/test_clock_calibration_mpi.cpp $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CALIBRATION_CPPFLAGS) $(CXXFLAGS) -Isrc $< -o $@ $(LDFLAGS) $(LDLIBS)

check: test_traffic test_timeline
	./test_traffic
	./test_timeline

clean:
	rm -f chronocomm test_traffic test_timeline test_chronocomm_mpi test_clock_calibration_mpi .clock-calibration

.PHONY: all check clean FORCE
.DEFAULT_GOAL := all
