CXX      = g++
CXXFLAGS = -std=c++20 -O3 -march=native -Wall -Wextra -pthread
TARGET   = mcast_node

all: $(TARGET)

$(TARGET): main.cpp node.hpp config.hpp rt.hpp
	$(CXX) $(CXXFLAGS) main.cpp -o $(TARGET)

clean:
	rm -f $(TARGET) *.csv *.png
