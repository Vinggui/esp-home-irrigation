#pragma once

#include <functional>
#include <map>

#include <ArduinoJson.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>

#include "api/WebAPITypes.hpp"
#include "logger/Logger.hpp"

namespace Web {

#define MAX_NUM_CALLBACKS 5
#define MAX_NUM_SNAPSHOT_CALLBACKS 2
LOG_NAME(webServerLogger, "WebServer");

class WebServer {
public:
    using StateSnapshotCallback = void (*)(void* ctx, JsonDocument &message);

    WebServer(int port = 80);
    void begin();
    void registerCallback(Api::RequestType type, Api::ApiHandlerFunction cb, void* callerCtx);
    void registerStateSnapshotCallback(StateSnapshotCallback cb, void* ctx);
    void broadcastMessage(const JsonDocument &message);
    void update();

private:
    // Network events arrive on another task. They are queued here and handled in
    // update(), so that only the main loop ever touches the zones.
    struct ClientEvent {
        uint32_t clientId;
        char* message; // heap copy owned by the event, nullptr for a new connection
    };

    void receiveWebSocketData(uint32_t clientId, void *arg, uint8_t *data, size_t len);
    void queueEvent(uint32_t clientId, const String* message);
    void handleMessage(const char* message);
    void sendStateSnapshots(uint32_t clientId);

    void onEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type,
                 void *arg, uint8_t *data, size_t len);

    void initWebSocket();

    AsyncWebServer m_server;
    AsyncWebSocket m_ws;
    JsonDocument m_jsonDoc;

    // For simplicity, we use a simple array with a fixed size for all expected callbacks.
    struct ApiCallbackEntry {
        uint8_t type;
        Api::ApiHandlerFunction cb;
        void* ctx{nullptr};
    };
    int m_callbackCount{0};
    ApiCallbackEntry m_expectedRegistredCallbacks[MAX_NUM_CALLBACKS];
    struct SnapshotCallbackEntry {
        StateSnapshotCallback cb;
        void* ctx;
    };
    int m_snapshotCallbackCount{0};
    SnapshotCallbackEntry m_snapshotCallbacks[MAX_NUM_SNAPSHOT_CALLBACKS];

    QueueHandle_t m_eventQueue{nullptr};
    std::map<uint32_t, String> m_partialMessages; // only used on the network task
    unsigned long m_lastCleanupMs{0};
};

}; // namespace Web