# Build everything:   make
# Run unit tests:     make test
# Remove binaries:    make clean
#
# -std=c++17  use the C++17 standard
# -pthread    needed for std::thread / std::mutex
# -Wall -Wextra  show helpful warnings

CXX      = g++
CXXFLAGS = -std=c++17 -Wall -Wextra -pthread

all: server client

server: server.cpp commands.cpp storage.cpp common.h commands.h storage.h
	$(CXX) $(CXXFLAGS) -o server server.cpp commands.cpp storage.cpp

client: client.cpp common.h
	$(CXX) $(CXXFLAGS) -o client client.cpp

tests: tests.cpp commands.cpp storage.cpp common.h commands.h storage.h
	$(CXX) $(CXXFLAGS) -o tests tests.cpp commands.cpp storage.cpp

test: tests
	./tests

clean:
	rm -f server client tests test_users.txt test_messages.txt messages.txt.tmp

.PHONY: all test clean
