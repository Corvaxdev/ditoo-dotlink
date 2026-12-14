// Public builds take the peer from a one-time local USB setup.
#include "paired.h"
#include <Arduino.h>
#include <Preferences.h>
#include <esp_mac.h>
#include <cstring>

uint8_t pairedAddress[6];
char pairedText[18];

namespace {
constexpr char key[] = "speaker";
constexpr char storeName[] = "ditoobridge";
constexpr char format[] = "%02x:%02x:%02x:%02x:%02x:%02x";

bool valid(const uint8_t *addr) {
    unsigned any = 0, all = 255;
    for (unsigned i = 0; i < 6; ++i) {
        any |= addr[i];
        all &= addr[i];
    }
    return any && all != 255;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parsePeer(const char *text, uint8_t *out) {
    if (strlen(text) != 17) return false;
    for (unsigned i = 0; i < 6; ++i) {
        const int hi = hexDigit(text[3*i]), lo = hexDigit(text[3*i+1]);
        if (hi < 0 || lo < 0 || (i < 5 && text[3*i+2] != ':')) return false;
        out[i] = uint8_t(hi*16 + lo);
    }
    return valid(out);
}

bool readPeer(Preferences &prefs) {
    return prefs.isKey(key) && prefs.getBytesLength(key) == sizeof(pairedAddress) &&
        prefs.getBytes(key, pairedAddress, sizeof(pairedAddress)) == sizeof(pairedAddress) &&
        valid(pairedAddress);
}
}

void printBridgeAddress() {
    uint8_t addr[6];
    if (esp_read_mac(addr, ESP_MAC_BT) != ESP_OK) {
        Serial.println("BTADDR unavailable");
        return;
    }
    Serial.print("BTADDR ");
    Serial.printf(format, addr[0],addr[1],addr[2],addr[3],addr[4],addr[5]);
    Serial.println();
}

void loadPairedSpeaker() {
    Preferences prefs;
    if (prefs.begin(storeName, true)) {
        const bool ok = readPeer(prefs);
        prefs.end();
        if (ok) {
            const uint8_t *a = pairedAddress;
            snprintf(pairedText, sizeof(pairedText), format, a[0],a[1],a[2],a[3],a[4],a[5]);
            return;
        }
    }

    // No BLE, Wi-Fi or account operations until a peer has been provisioned.
    Serial.println("SETUP use BTADDR and PAIR <speaker-address> over USB");
    char line[24] = {};
    size_t n = 0;
    bool bad = false;
    for (;;) {
        if (!Serial.available()) { delay(10); continue; }
        const int c = Serial.read();
        if (c < 0) continue;
        if (c != '\r' && c != '\n') {
            if (c < 32 || c > 126 || n >= sizeof(line)-1) bad = true;
            else if (!bad) line[n++] = char(c);
            continue;
        }
        line[n] = 0;
        uint8_t requested[6];
        if (!bad && !strcmp(line, "BTADDR")) printBridgeAddress();
        else if (!bad && !strncmp(line, "PAIR ", 5) && parsePeer(line+5, requested)) {
            bool ok = prefs.begin(storeName, false);
            if (ok) {
                // Refuse to overwrite an existing binding, including a corrupt record.
                ok = !prefs.isKey(key) && prefs.putBytes(key, requested, 6) == 6 &&
                     readPeer(prefs) && !memcmp(requested, pairedAddress, 6);
                prefs.end();
            }
            if (ok) {
                Serial.println("PAIR saved; restarting");
                Serial.flush();
                ESP.restart();
            } else Serial.println("PAIR storage error");
        } else if (bad || n) Serial.println("SETUP needs BTADDR or PAIR <speaker-address>");
        memset(line, 0, sizeof(line));
        n = 0;
        bad = false;
    }
}
