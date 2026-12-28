#ifndef TELEGRAM_ESP_H
#define TELEGRAM_ESP_H

#include "TelegramAPI.h"

#if defined(ESP8266)

#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiClientSecureBearSSL.h>
using TelegramESPClient = BearSSL::WiFiClientSecure;

#else // ESP32 Family

#include <WiFi.h>
#include <WiFiClientSecure.h>
using TelegramESPClient = WiFiClientSecure;

#endif

// Base-from-member: гарантирует, что client создаётся раньше TelegramAPI и уничтожается позже
struct TelegramESPClientHolder {
    TelegramESPClient client;
};

class TelegramESP : private TelegramESPClientHolder, public TelegramAPI<TelegramESPClient> {
public:
    using TelegramESPClientHolder::client;

    TelegramESP() : TelegramESPClientHolder(), TelegramAPI<TelegramESPClient>(client) {
        client.setInsecure();
        #if defined(ESP8266)
        client.setBufferSizes(1024, 512);
        #endif
    }
};

#endif
