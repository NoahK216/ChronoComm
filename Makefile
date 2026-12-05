MPICXX ?= mpicxx
CXXFLAGS ?= -O3 -std=c++17 -Wall -Wextra -Wpedantic
LDFLAGS ?=

COMMON_SOURCES = src/chronocomm_util.cpp
HEADERS = src/chronocomm_util.hpp src/moment.hpp src/timeline.hpp

all: chronocomm

chronocomm: src/chronocomm.cpp $(COMMON_SOURCES) $(HEADERS)
	$(MPICXX) $(CXXFLAGS) $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

test_traffic: tests/test_traffic.cpp $(COMMON_SOURCES) $(HEADERS)
	$(MPICXX) $(CXXFLAGS) -Isrc $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

test_timeline: tests/test_timeline.cpp $(COMMON_SOURCES) src/chronocomm.cpp $(HEADERS)
	$(MPICXX) $(CXXFLAGS) -Isrc tests/test_timeline.cpp $(COMMON_SOURCES) -o $@ $(LDFLAGS) $(LDLIBS)

test_chronocomm_mpi: tests/test_chronocomm_mpi.cpp $(COMMON_SOURCES) src/chronocomm.cpp $(HEADERS)
	$(MPICXX) $(CXXFLAGS) -Isrc tests/test_chronocomm_mpi.cpp $(COMMON_SOURCES) -o $@ $(LDFLAGS) $(LDLIBS)

check: test_traffic test_timeline
	./test_traffic
	./test_timeline

clean:
	rm -f chronocomm test_traffic test_timeline test_chronocomm_mpi

.PHONY: all check clean
