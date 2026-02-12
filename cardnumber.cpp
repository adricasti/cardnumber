#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include <string>
#include <iostream>
#include <thread>
#include <atomic>
#include <mutex>
#include <chrono>
#include <iomanip>
#include <sstream>

#ifdef __APPLE__
#include <PCSC/winscard.h>
#include <PCSC/wintypes.h>
#else
#include <winscard.h>
#endif

// ANSI Color Codes
#define ANSI_COLOR_RESET   "\x1b[0m"
#define ANSI_COLOR_WHITE   "\x1b[37m"
#define ANSI_COLOR_BRIGHT_WHITE "\x1b[97m"
#define ANSI_CLEAR_SCREEN "\x1b[2J"
#define ANSI_CURSOR_HOME "\x1b[H"
#define ANSI_ERASE_LINE   "\x1b[K"

struct ReaderState {
    std::string name;
    std::string atr;
    bool cardPresent;
    SCARD_READERSTATE state;
};

std::vector<ReaderState> readers;
std::mutex displayMutex;
std::atomic<bool> running(true);
SCARDCONTEXT hContext;

std::string hexStr(const uint8_t* data, int len) {
    std::stringstream ss;
    ss << std::hex;
    for (int i = 0; i < len; ++i)
        ss << std::setw(2) << std::setfill('0') << (int)data[i];
    return ss.str();
}

void render() {
    std::lock_guard<std::mutex> lock(displayMutex);
    
    // Move cursor to home, don't clear screen to avoid flicker, just overwrite
    std::cout << ANSI_CURSOR_HOME;
    std::cout << "Readers\n";

    for (size_t i = 0; i < readers.size(); ++i) {
        bool isLast = (i == readers.size() - 1);
        std::cout << (isLast ? "\u2514 " : "\u251C "); // └ or ├
        
        if (readers[i].cardPresent) {
            std::cout << ANSI_COLOR_BRIGHT_WHITE << readers[i].name;
            if (!readers[i].atr.empty()) {
                std::cout << " (" << readers[i].atr << ")";
            }
        } else {
             std::cout << ANSI_COLOR_WHITE << readers[i].name;
        }
        std::cout << ANSI_COLOR_RESET << ANSI_ERASE_LINE << "\n";
    }
    std::cout.flush();
}

void monitorThread() {
    while (running) {
        std::vector<SCARD_READERSTATE> rgReaderStates;
        
        {
            std::lock_guard<std::mutex> lock(displayMutex);
             rgReaderStates.resize(readers.size());
            for (size_t i = 0; i < readers.size(); ++i) {
                // Initialize clean structure to avoid carrying over garbage
                memset(&rgReaderStates[i], 0, sizeof(SCARD_READERSTATE));
                rgReaderStates[i].szReader = readers[i].name.c_str(); 
                rgReaderStates[i].dwCurrentState = readers[i].state.dwCurrentState;
                // SCardGetStatusChange matches dwCurrentState against actual state.
                // We are maintaining state in readers[i].state
            }
        }


        // Wait for status change (infinite timeout or specific valid timeout)
        // We use a timeout to allow the thread to check 'running' flag periodically
        LONG rv = SCardGetStatusChange(hContext, 1000, rgReaderStates.data(), readers.size());

        if (rv == SCARD_S_SUCCESS) {
             bool changed = false;
             std::lock_guard<std::mutex> lock(displayMutex);
             
             for (size_t i = 0; i < readers.size(); ++i) {
                // Update internal state
                // Mask out SCARD_STATE_CHANGED so PCSC knows we've handled it and waits for next change
                readers[i].state.dwCurrentState = rgReaderStates[i].dwEventState & ~SCARD_STATE_CHANGED; 
                readers[i].state.dwCurrentState = rgReaderStates[i].dwEventState; // Sync current with event
                readers[i].state.dwEventState = rgReaderStates[i].dwEventState;

                bool wasPresent = readers[i].cardPresent;
                bool isPresent = (rgReaderStates[i].dwEventState & SCARD_STATE_PRESENT);
                
                readers[i].cardPresent = isPresent;

                if (isPresent) {
                    readers[i].atr = hexStr(rgReaderStates[i].rgbAtr, rgReaderStates[i].cbAtr);
                } else {
                    readers[i].atr.clear();
                }

                if (wasPresent != isPresent || (isPresent && readers[i].atr != hexStr(rgReaderStates[i].rgbAtr, rgReaderStates[i].cbAtr))) {
                    changed = true;
                }
             }
        }
        
        // Always render to keep UI fresh
        render(); 
    }
}


int main() {
    LONG rv;

    rv = SCardEstablishContext(SCARD_SCOPE_SYSTEM, NULL, NULL, &hContext);
    if (rv != SCARD_S_SUCCESS) {
        std::cerr << "SCardEstablishContext failed: 0x" << std::hex << rv << std::endl;
        return 1;
    }

    DWORD dwReaders = 0;
    rv = SCardListReaders(hContext, NULL, NULL, &dwReaders);
    if (rv != SCARD_S_SUCCESS && rv != SCARD_E_NO_READERS_AVAILABLE) {
        std::cerr << "SCardListReaders (Get Size) failed: 0x" << std::hex << rv << std::endl;
        SCardReleaseContext(hContext);
        return 1;
    }

    if (rv == SCARD_E_NO_READERS_AVAILABLE || dwReaders == 0) {
        std::cout << "Readers\n";
        std::cout << "(No readers found)\n";
        SCardReleaseContext(hContext);
        return 0;
    }

    std::vector<char> mszReaders(dwReaders);
    rv = SCardListReaders(hContext, NULL, &mszReaders[0], &dwReaders);
    if (rv != SCARD_S_SUCCESS) {
         std::cerr << "SCardListReaders failed: 0x" << std::hex << rv << std::endl;
         SCardReleaseContext(hContext);
         return 1;
    }

    // Parse multi-string
    char *p = &mszReaders[0];
    // Check if double null terminated or just check bound
    // The buffer returned by SCardListReaders ends with two null characters.
    // But we iterate until we hit an empty string.
    while (*p != '\0') {
        ReaderState rs;
        rs.name = std::string(p);
        rs.cardPresent = false;
        rs.state.szReader = p; // Will be updated in loop, but nice to have
        rs.state.dwCurrentState = SCARD_STATE_UNAWARE;
        readers.push_back(rs);
        p += strlen(p) + 1;
    }

    // Clear screen once
    std::cout << ANSI_CLEAR_SCREEN;
    render();

    std::thread monitor(monitorThread);

    // Keep main thread alive or wait for input
    std::cout << "\nPress Enter to exit...\n";
    std::cin.get();

    running = false;
    monitor.join();

    SCardReleaseContext(hContext);
    return 0;
}
