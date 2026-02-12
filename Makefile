CC = clang++
CFLAGS = -framework PCSC -target arm64-apple-macos11 -std=c++17
TARGET = cardnumber

all: $(TARGET)

$(TARGET): cardnumber.cpp
	$(CC) $(CFLAGS) -o $(TARGET) cardnumber.cpp

clean:
	rm -f $(TARGET)

run: $(TARGET)
	./$(TARGET)
