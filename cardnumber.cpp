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
    std::string cardInfo;
    bool cardPresent;
    SCARD_READERSTATE state;
};

std::vector<ReaderState> readers;
std::mutex displayMutex;
std::atomic<bool> running(true);
SCARDCONTEXT hContext;

struct CardSequenceResult {
    std::string uid;
    std::string selectResponse;
    std::string summary;
};

std::string hexStr(const uint8_t* data, int len) {
    std::stringstream ss;
    ss << std::hex;
    for (int i = 0; i < len; ++i)
        ss << std::setw(2) << std::setfill('0') << (int)data[i];
    return ss.str();
}

std::string trimStatusWord(const std::string& response) {
    if (response.size() >= 4 && response.substr(response.size() - 4) == "9000") {
        return response.substr(0, response.size() - 4);
    }

    return response;
}

bool transmitApdu(SCARDHANDLE hCard, DWORD dwProtocol, const uint8_t* apdu, DWORD apduLength, std::string& responseHex) {
    const SCARD_IO_REQUEST* pci = (dwProtocol == SCARD_PROTOCOL_T1) ? SCARD_PCI_T1 : SCARD_PCI_T0;
    uint8_t response[258];
    DWORD responseLength = sizeof(response);

    LONG rv = SCardTransmit(hCard, pci, apdu, apduLength, NULL, response, &responseLength);
    if (rv != SCARD_S_SUCCESS) {
        std::stringstream ss;
        ss << "SCardTransmit failed: 0x" << std::hex << rv;
        responseHex = ss.str();
        return false;
    }

    responseHex = hexStr(response, static_cast<int>(responseLength));
    return true;
}

CardSequenceResult readCardSequence(const std::string& readerName) {
    CardSequenceResult result;

    SCARDHANDLE hCard = 0;
    DWORD dwProtocol = 0;
    LONG rv = SCardConnect(hContext, readerName.c_str(), SCARD_SHARE_SHARED, SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1, &hCard, &dwProtocol);
    if (rv != SCARD_S_SUCCESS) {
        std::stringstream ss;
        ss << "SCardConnect failed: 0x" << std::hex << rv;
        result.summary = ss.str();
        return result;
    }

    const uint8_t getUidApdu[] = {0xFF, 0xCA, 0x00, 0x00, 0x00};
    const uint8_t selectIssuerApdu[] = {0x00, 0xA4, 0x04, 0x00, 0x00};

    std::string uidResponse;
    std::string selectResponse;
    std::string errors;

    if (transmitApdu(hCard, dwProtocol, getUidApdu, sizeof(getUidApdu), uidResponse)) {
        result.uid = trimStatusWord(uidResponse);
    } else {
        errors = uidResponse;
    }

    if (transmitApdu(hCard, dwProtocol, selectIssuerApdu, sizeof(selectIssuerApdu), selectResponse)) {
        result.selectResponse = selectResponse;
    } else {
        if (!errors.empty()) {
            errors += " | ";
        }
        errors += selectResponse;
    }

    rv = SCardDisconnect(hCard, SCARD_LEAVE_CARD);
    if (rv != SCARD_S_SUCCESS) {
        std::stringstream ss;
        ss << "SCardDisconnect failed: 0x" << std::hex << rv;
        if (!errors.empty()) {
            errors += " | ";
        }
        errors += ss.str();
    }

    std::stringstream ss;
    ss << "UID: ";
    if (!result.uid.empty()) {
        ss << result.uid;
    } else {
        ss << "<none>";
    }
    ss << " | SELECT: ";
    if (!result.selectResponse.empty()) {
        ss << result.selectResponse;
    } else {
        ss << "<none>";
    }

    if (!errors.empty()) {
        ss << " | " << errors;
    }

    result.summary = ss.str();

    return result;
}

void render() {
    std::lock_guard<std::mutex> lock(displayMutex);
    
    // Move cursor to home, don't clear screen to avoid flicker, just overwrite
    std::cout << ANSI_CURSOR_HOME;
    std::cout << "Readers\n";

    for (size_t i = 0; i < readers.size(); ++i) {
        bool isLast = (i == readers.size() - 1);
        const char* branch = isLast ? "\u2514 " : "\u251C "; // └ or ├

        if (readers[i].cardPresent) {
            std::cout << branch << ANSI_COLOR_BRIGHT_WHITE << readers[i].name;
            if (!readers[i].atr.empty()) {
                std::cout << " (" << readers[i].atr << ")";
            }
        } else {
            std::cout << branch << ANSI_COLOR_WHITE << readers[i].name;
        }
        std::cout << ANSI_COLOR_RESET << ANSI_ERASE_LINE << "\n";

        std::cout << "  ";
        if (readers[i].cardPresent && !readers[i].cardInfo.empty()) {
            std::cout << ANSI_COLOR_BRIGHT_WHITE << readers[i].cardInfo;
        }
        std::cout << ANSI_COLOR_RESET << ANSI_ERASE_LINE << "\n";
    }
    std::cout.flush();
}

void monitorThread() {
    while (running) {
        std::vector<SCARD_READERSTATE> rgReaderStates;
        std::vector<size_t> newlyPresentReaders;
        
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
                    if (!wasPresent) {
                        newlyPresentReaders.push_back(i);
                    }
                } else {
                    readers[i].atr.clear();
                    readers[i].cardInfo.clear();
                }

             }
        }

        for (size_t index : newlyPresentReaders) {
            CardSequenceResult cardResult = readCardSequence(readers[index].name);

            std::lock_guard<std::mutex> lock(displayMutex);
            if (index < readers.size() && readers[index].cardPresent) {
                readers[index].cardInfo = cardResult.summary;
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
        rs.cardInfo.clear();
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
