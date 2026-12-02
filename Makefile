# Build everything:   make
# Run unit tests:     make test
# Rebuild guide.pdf:  make guide      (needs pdflatex; source is in guide/)
# Rebuild design.pdf: make design     (needs pdflatex; source is in design/)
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

# The design document. Three passes: contents, references, "Page X of Y".
design: design.pdf

design.pdf: design/design.tex
	cd design && for pass in 1 2 3; do \
	    pdflatex -interaction=nonstopmode -halt-on-error design.tex > /dev/null \
	    || { tail -n 30 design.log; exit 1; }; \
	done
	cp design/design.pdf design.pdf

clean:
	rm -f server client tests test_users.txt test_messages.txt messages.txt.tmp
	rm -f guide/*.aux guide/*.log guide/*.toc guide/*.out guide/guide.pdf
	rm -f design/*.aux design/*.log design/*.toc design/*.out design/design.pdf

.PHONY: all test guide design clean
