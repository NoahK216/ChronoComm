MPICXX ?= mpicxx
CFLAGS ?= -O3 -std=c11 -Wall -Wextra -Wpedantic
CXXFLAGS ?= -O3 -std=c++17 -Wall -Wextra -Wpedantic
LDFLAGS ?=

all: chronocomm wtime_sync

clean:
	rm -f chronocomm wtime_sync test_traffic test_chronocomm_mpi

chronocomm: chronocomm.cpp chronocomm_util.cpp chronocomm_util.hpp moment.hpp running_median.c running_median.h
	$(MPICXX) $(CXXFLAGS) $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

wtime_sync: wtime_sync.cpp
	$(MPICXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS) $(LDLIBS)

.PHONY: all clean

# CLI and connection-graph tests do not need an MPI launcher.
test_traffic: test_traffic.cpp chronocomm_util.cpp chronocomm_util.hpp moment.hpp running_median.c running_median.h
	$(MPICXX) $(CXXFLAGS) $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

check: test_traffic
	./test_traffic

.PHONY: check

# Run on three ranks for stars, four for stars with inactive ranks plus pairs,
# or another even rank count for disjoint pairs.
test_chronocomm_mpi: test_chronocomm_mpi.cpp chronocomm.cpp chronocomm_util.cpp chronocomm_util.hpp moment.hpp running_median.c running_median.h
	$(MPICXX) $(CXXFLAGS) test_chronocomm_mpi.cpp chronocomm_util.cpp running_median.c -o $@ $(LDFLAGS) $(LDLIBS)
