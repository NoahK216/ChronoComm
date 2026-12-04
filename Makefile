MPICXX ?= mpicxx
CFLAGS ?= -O3 -std=c11 -Wall -Wextra -Wpedantic
CXXFLAGS ?= -O3 -std=c++17 -Wall -Wextra -Wpedantic
LDFLAGS ?=

all: chronocomm

clean:
	rm -f chronocomm

chronocomm: src/chronocomm.cpp src/chronocomm_util.cpp src/chronocomm_util.hpp src/moment.hpp src/running_median.c src/running_median.h
	$(MPICXX) $(CXXFLAGS) $(filter %.cpp %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

.PHONY: all clean
