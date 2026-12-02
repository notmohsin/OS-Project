# Build everything:   make
# Run unit tests:     make test
# Rebuild guide.pdf:  make guide      (needs pdflatex; source is in guide/)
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

# The guide pulls the real source files into its code listings, so it is
# rebuilt whenever a source file changes. pdflatex runs twice so that the
# table of contents and cross-references are filled in.
guide: guide.pdf

guide.pdf: guide/*.tex *.cpp *.h Makefile
	cd guide && for pass in 1 2; do \
	    pdflatex -interaction=nonstopmode -halt-on-error guide.tex > /dev/null \
	    || { tail -n 30 guide.log; exit 1; }; \
	done
	cp guide/guide.pdf guide.pdf

clean:
	rm -f server client tests test_users.txt test_messages.txt messages.txt.tmp
	rm -f guide/*.aux guide/*.log guide/*.toc guide/*.out guide/guide.pdf

.PHONY: all test guide clean
