MPICXX ?= mpicxx
CXXFLAGS ?= -O3 -std=c++17 -Wall -Wextra -Wpedantic
LDFLAGS ?=

COMMON_SOURCES = src/chronocomm_util.cpp src/report.cpp
HEADERS = src/report.hpp src/chronocomm_util.hpp src/moment.hpp src/timeline.hpp src/clock_calibration.hpp

all: chronocomm

chronocomm: src/chronocomm.cpp $(COMMON_SOURCES) $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CXXFLAGS) $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

test_traffic: tests/test_traffic.cpp $(COMMON_SOURCES) $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

test_report: tests/test_report.cpp $(COMMON_SOURCES) $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

test_csv: tests/test_csv.cpp $(COMMON_SOURCES) $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

test_timeline: tests/test_timeline.cpp $(COMMON_SOURCES) src/chronocomm.cpp $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc tests/test_timeline.cpp $(COMMON_SOURCES) -o $@ $(LDFLAGS) $(LDLIBS)

test_chronocomm_mpi: tests/test_chronocomm_mpi.cpp $(COMMON_SOURCES) src/chronocomm.cpp $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc tests/test_chronocomm_mpi.cpp $(COMMON_SOURCES) -o $@ $(LDFLAGS) $(LDLIBS)

test_clock_calibration_mpi: tests/test_clock_calibration_mpi.cpp $(HEADERS)
	$(MPICXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc $< -o $@ $(LDFLAGS) $(LDLIBS)

check: test_traffic test_timeline test_csv test_report
	./test_traffic
	./test_timeline
	./test_report
	python3 tests/test_csv.py

clean:
	rm -f chronocomm test_traffic test_timeline test_csv test_report test_chronocomm_mpi test_clock_calibration_mpi

.PHONY: all check clean
