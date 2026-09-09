CC = clang++
CFLAGS = -framework PCSC -std=c++17
TARGET = cardnumber

all: $(TARGET)

$(TARGET): cardnumber.cpp
	$(CC) $(CFLAGS) -o $(TARGET) cardnumber.cpp

clean:
	rm -f $(TARGET)

run: $(TARGET)
	./$(TARGET)
