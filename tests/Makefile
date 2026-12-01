# host-side unit tests, built with the normal system compiler
CXX ?= g++
CXXFLAGS ?= -std=gnu++14 -O1 -g -Wall -Wextra -Werror -pthread
CPPFLAGS += -I../source -I../library -DSHORTTUBE_HOST_TEST

SRCS := test_main.cpp test_dns.cpp test_tiktok.cpp ../source/network/dns_resolver.cpp ../source/providers/tiktok/tiktok_parser.cpp ../source/providers/tiktok/session.cpp
BIN := run_tests

all: $(BIN)
	./$(BIN)

$(BIN): $(SRCS) $(wildcard *.hpp) $(wildcard ../source/network/*.hpp) $(wildcard ../source/providers/*.hpp ../source/providers/tiktok/*.hpp) $(wildcard ../source/network/*.cpp ../source/providers/tiktok/*.cpp) $(wildcard fixtures/*)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -o $@ $(SRCS)

clean:
	rm -f $(BIN)

.PHONY: all clean
