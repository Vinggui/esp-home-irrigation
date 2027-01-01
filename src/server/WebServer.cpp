// WebSocket server handling
#include "server/WebServer.hpp"
#include <LittleFS.h>

namespace Web {

namespace {
 constexpr size_t MAX_MESSAGE_SIZE = 8192;
 constexpr UBaseType_t EVENT_QUEUE_LENGTH = 16;

 // A browser lets any website open a socket to a device on the local network, and
 // names the website in Origin. Only the controller's own page may send commands.
 // Programs and relays that send no Origin are accepted.
 bool isSameOrigin(AsyncWebServerRequest* request) {
    if (!request->hasHeader("Origin")) {
      return true;
    }
    String origin = request->header("Origin");
    const int schemeEnd = origin.indexOf("://");
    if (schemeEnd >= 0) {
      origin.remove(0, schemeEnd + 3);
    }
    return origin.equalsIgnoreCase(request->host());
 }

 uint8_t getRequestTypeByString(const char* str) {
    static const struct {
      const char* name;
      Api::RequestType type;
    } api_handlers[] = {
      { "get_all_configs", Api::RequestType::GET_ALL_CONFIGS },
      { "set_zone_state",  Api::RequestType::SET_ZONE_STATE  },
      { "set_mqtt_config", Api::RequestType::SET_MQTT_CONFIG }
    };

    for (auto &h : api_handlers) {
      if (strcmp(str, h.name) == 0) {
        return static_cast<uint8_t>(h.type);
      }
    }
    return 255; // Invalid type
}
} // namespace

WebServer::WebServer(int port) : m_server(AsyncWebServer(port)), m_ws(AsyncWebSocket("/ws")) {}

void WebServer::begin() {
    m_eventQueue = xQueueCreate(EVENT_QUEUE_LENGTH, sizeof(ClientEvent));
    initWebSocket();

    if (!LittleFS.begin()) {
      LOG_ERROR_PGM(webServerLogger, F("LittleFS mount failed, the web page is unavailable"));
    }

    size_t total = LittleFS.totalBytes();
    size_t used  = LittleFS.usedBytes();
    LOG_INFO(webServerLogger, "LittleFS mounted: %u bytes total, %u bytes used", total, used);
    m_server.begin();
}

void WebServer::initWebSocket() {
  auto callback = [this](AsyncWebSocket *server, AsyncWebSocketClient *client,
                         AwsEventType type, void *arg, uint8_t *data, size_t len) {
    this->onEvent(server, client, type, arg, data, len);
  };
  m_ws.onEvent(callback);
  m_ws.handleHandshake(isSameOrigin);
  m_server.addHandler(&m_ws);// Serve the index.html file from the root
  m_server.on("/", HTTP_GET, [](AsyncWebServerRequest *request){
    request->send(LittleFS, "/index.html", "text/html");
  });
  // Serve other static files
  m_server.serveStatic("/", LittleFS, "/");
}

void WebServer::registerStateSnapshotCallback(StateSnapshotCallback cb, void* ctx) {
  if (m_snapshotCallbackCount < MAX_NUM_SNAPSHOT_CALLBACKS) {
    m_snapshotCallbacks[m_snapshotCallbackCount++] = { cb, ctx };
  }
}

void WebServer::sendStateSnapshots(uint32_t clientId) {
  for (int i = 0; i < m_snapshotCallbackCount; ++i) {
    JsonDocument snapshotDoc;
    m_snapshotCallbacks[i].cb(m_snapshotCallbacks[i].ctx, snapshotDoc);

    String jsonBuffer;
    serializeJson(snapshotDoc, jsonBuffer);
    m_ws.text(clientId, jsonBuffer);
  }
}

void WebServer::queueEvent(uint32_t clientId, const String* message) {
  ClientEvent event{clientId, message ? strdup(message->c_str()) : nullptr};
  if (message && !event.message) {
    LOG_ERROR_PGM(webServerLogger, F("Out of memory, message dropped"));
    return;
  }
  if (!m_eventQueue || xQueueSend(m_eventQueue, &event, 0) != pdTRUE) {
    LOG_ERROR_PGM(webServerLogger, F("Event queue full, message dropped"));
    free(event.message);
  }
}

void WebServer::receiveWebSocketData(uint32_t clientId, void *arg, uint8_t *data, size_t len) {
  const AwsFrameInfo *info = static_cast<AwsFrameInfo*>(arg);
  if (info->message_opcode != WS_TEXT) {
    LOG_ERROR_PGM(webServerLogger, F("Invalid WebSocket message"));
    return;
  }

  // Messages larger than one network packet arrive in several pieces
  if (info->num == 0 && info->index == 0) {
    m_partialMessages[clientId] = String();
  }
  auto partial = m_partialMessages.find(clientId);
  if (partial == m_partialMessages.end()) {
    return; // Rest of a message that was already refused
  }
  if (partial->second.length() + len > MAX_MESSAGE_SIZE ||
      !partial->second.concat(reinterpret_cast<const char*>(data), len)) {
    LOG_ERROR_PGM(webServerLogger, F("WebSocket message too large"));
    m_partialMessages.erase(partial);
    return;
  }

  if (info->final && info->index + len == info->len) {
    queueEvent(clientId, &partial->second);
    m_partialMessages.erase(partial);
  }
}

void WebServer::handleMessage(const char* message) {
  DeserializationError error = deserializeJson(m_jsonDoc, message);
  if (error) {
    LOG_ERROR(webServerLogger, "deserializeJson() failed: %s", error.c_str());
    return;
  }

  // Assert the resquest has a valid command type
  if (!m_jsonDoc["api_handler"].is<const char*>()) {
    LOG_ERROR_PGM(webServerLogger, F("Invalid request: api_handler is not a string"));
    return;
  }
  const char* command = m_jsonDoc["api_handler"];
  uint8_t requestType = getRequestTypeByString(command);
  if (requestType == 255) {
    LOG_ERROR_PGM(webServerLogger, F("Invalid request: unknown api handler"));
    return;
  }

  for (int i = 0; i < m_callbackCount; ++i) {
    if (requestType == m_expectedRegistredCallbacks[i].type) {
      LOG_DEBUG(webServerLogger, "Found Callback for api handler: %s", command);
      m_expectedRegistredCallbacks[i].cb(m_jsonDoc, m_expectedRegistredCallbacks[i].ctx);
      return;
    }
  }
}

void WebServer::onEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type,
             void *arg, uint8_t *data, size_t len) {
  switch (type) {
    case WS_EVT_CONNECT:
      LOG_INFO(webServerLogger, "WebSocket client #%u connected from %s", client->id(), client->remoteIP().toString().c_str());
      queueEvent(client->id(), nullptr);
      break;
    case WS_EVT_DISCONNECT:
      LOG_INFO(webServerLogger, "WebSocket client #%u disconnected", client->id());
      m_partialMessages.erase(client->id());
      break;
    case WS_EVT_DATA:
      receiveWebSocketData(client->id(), arg, data, len);
      break;
    default:
      break;
  }
}

void WebServer::registerCallback(Api::RequestType type, Api::ApiHandlerFunction cb, void* ctx) {
  m_expectedRegistredCallbacks[m_callbackCount++] = {
    static_cast<uint8_t>(type),
    cb,
    ctx
  };
}

void WebServer::broadcastMessage(const JsonDocument &message) {
  // Serialize the JSON document to a string
  String jsonBuffer;
  serializeJson(message, jsonBuffer);
  m_ws.textAll(jsonBuffer);
}

void WebServer::update() {
  ClientEvent event;
  while (m_eventQueue && xQueueReceive(m_eventQueue, &event, 0) == pdTRUE) {
    if (event.message) {
      handleMessage(event.message);
      free(event.message);
    } else {
      sendStateSnapshots(event.clientId);
    }
  }

  if (millis() - m_lastCleanupMs >= 1000) {
    m_lastCleanupMs = millis();
    m_ws.cleanupClients();
  }
}

} // namespace Web
