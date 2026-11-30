CXX      := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -O2 -pthread -Iinclude
LDFLAGS  := -pthread -lncurses -lrt

TSAN_FLAGS := -std=c++17 -Wall -Wextra -g -O1 -fsanitize=thread -pthread -Iinclude

SRCS := src/main.cpp src/worker.cpp src/parser.cpp src/metrics.cpp src/shm_ipc.cpp
OBJS := $(SRCS:.cpp=.o)

TARGET := logpulse
LOGGEN := loggen

.PHONY: all clean run gen tsan

all: $(TARGET) $(LOGGEN)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

$(LOGGEN): src/loggen.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<

%.o: %.cpp include/logpulse.hpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

gen: $(LOGGEN)
	./$(LOGGEN) -n 1000000 data/access.log

run: all
	./$(TARGET) -m lote -t 4 data/access.log

tsan:
	$(CXX) $(TSAN_FLAGS) -o $(TARGET)_tsan $(SRCS) -lncurses -lrt

clean:
	rm -f $(OBJS) $(TARGET) $(LOGGEN) $(TARGET)_tsan data/*.log* *.csv
