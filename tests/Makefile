# host-side unit tests, built with the normal system compiler
CXX ?= g++
CXXFLAGS ?= -std=gnu++14 -O1 -g -Wall -Wextra -Werror -pthread
CPPFLAGS += -I../source -I../library -DSHORTTUBE_HOST_TEST

SRCS := test_main.cpp test_dns.cpp ../source/network/dns_resolver.cpp
BIN := run_tests

all: $(BIN)
	./$(BIN)

$(BIN): $(SRCS) $(wildcard *.hpp) $(wildcard ../source/network/*.hpp)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -o $@ $(SRCS)

clean:
	rm -f $(BIN)

.PHONY: all clean
