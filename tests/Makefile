# Host tests for code without Xbox dependencies.
CXX ?= g++
CXXFLAGS = -std=c++17 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../src

run: out/test_webform
	out/test_webform

out/test_webform: test_webform.cpp ../src/net/WebForm.cpp ../src/net/WebForm.h
	mkdir -p out
	$(CXX) $(CXXFLAGS) -o $@ test_webform.cpp ../src/net/WebForm.cpp

clean:
	rm -rf out

.PHONY: run clean
