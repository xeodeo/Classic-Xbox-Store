# Host tests for code without Xbox dependencies.
CXX ?= g++
PYTHON ?= python3
CXXFLAGS = -std=c++17 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../src -Iout/gen

run: out/test_webform out/test_lang out/test_settings_file out/test_segment_schedule out/test_download_queue out/test_xiso out/test_eta out/test_web_request out/test_web_pages
	out/test_webform
	out/test_lang
	out/test_settings_file
	out/test_segment_schedule
	out/test_download_queue
	out/test_xiso
	out/test_eta
	out/test_web_request
	out/test_web_pages
	$(PYTHON) -I test_make_lang.py

out/test_webform: test_webform.cpp ../src/net/WebForm.cpp ../src/net/WebForm.h
	mkdir -p out
	$(CXX) $(CXXFLAGS) -o $@ test_webform.cpp ../src/net/WebForm.cpp

out/gen/LangMessages.h: ../scripts/make_lang.py $(wildcard ../lang/*.txt) $(shell find ../src -name '*.cpp' -o -name '*.h')
	$(PYTHON) -I ../scripts/make_lang.py ../lang ../src out/gen

out/gen/LangTable.inc: out/gen/LangMessages.h

out/test_lang: test_lang.cpp ../src/ui/Lang.cpp ../src/ui/Lang.h out/gen/LangMessages.h out/gen/LangTable.inc
	$(CXX) $(CXXFLAGS) -o $@ test_lang.cpp ../src/ui/Lang.cpp

out/test_settings_file: test_settings_file.cpp ../src/store/SettingsFile.cpp ../src/store/SettingsFile.h ../src/ui/Lang.cpp out/gen/LangTable.inc
	$(CXX) $(CXXFLAGS) -o $@ test_settings_file.cpp ../src/store/SettingsFile.cpp ../src/ui/Lang.cpp

out/test_segment_schedule: test_segment_schedule.cpp ../src/store/SegmentSchedule.cpp ../src/store/SegmentSchedule.h
	mkdir -p out
	$(CXX) $(CXXFLAGS) -o $@ test_segment_schedule.cpp ../src/store/SegmentSchedule.cpp

out/test_download_queue: test_download_queue.cpp ../src/store/DownloadQueue.cpp ../src/store/DownloadQueue.h
	mkdir -p out
	$(CXX) $(CXXFLAGS) -o $@ test_download_queue.cpp ../src/store/DownloadQueue.cpp

out/test_xiso: test_xiso.cpp ../src/store/Xiso.cpp ../src/store/Xiso.h
	mkdir -p out
	$(CXX) $(CXXFLAGS) -o $@ test_xiso.cpp ../src/store/Xiso.cpp

out/test_eta: test_eta.cpp ../src/store/Eta.cpp ../src/store/Eta.h
	mkdir -p out
	$(CXX) $(CXXFLAGS) -o $@ test_eta.cpp ../src/store/Eta.cpp

out/test_web_request: test_web_request.cpp ../src/net/WebRequest.cpp ../src/net/WebRequest.h ../src/net/WebForm.cpp ../src/store/SettingsFile.cpp ../src/ui/Lang.cpp out/gen/LangTable.inc
	$(CXX) $(CXXFLAGS) -o $@ test_web_request.cpp ../src/net/WebRequest.cpp ../src/net/WebForm.cpp ../src/store/SettingsFile.cpp ../src/ui/Lang.cpp

out/test_web_pages: test_web_pages.cpp ../src/store/WebPages.cpp ../src/store/WebPages.h ../src/net/WebForm.cpp ../src/store/SettingsFile.cpp ../src/ui/Lang.cpp out/gen/LangTable.inc
	$(CXX) $(CXXFLAGS) -o $@ test_web_pages.cpp ../src/store/WebPages.cpp ../src/net/WebForm.cpp ../src/store/SettingsFile.cpp ../src/ui/Lang.cpp

clean:
	rm -rf out

.PHONY: run clean
