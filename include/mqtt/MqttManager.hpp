#pragma once

#include <ArduinoJson.h>
#include <mqtt_client.h>

#include "contants/globals.hpp"
#include "logger/Logger.hpp"
#include "server/WebServer.hpp"
#include "zone/ZoneManager.hpp"

namespace Mqtt {

LOG_NAME(mqttLogger, "Mqtt");

// Publishes the zones over MQTT and accepts commands for them.
// The topics are described in docs/MQTT.md.
class MqttManager {
public:
    MqttManager(Web::WebServer& webServer, Zone::ZoneManager& zoneManager);
    void begin();
    void update();

    void configApiHandler(const JsonDocument& request);
    void buildStatus(JsonDocument& out) const;
    void onClientEvent(int32_t eventId, esp_mqtt_event_handle_t event);

private:
    struct Config {
        bool enabled{false};
        String host;
        uint16_t port{1883};
        String username;
        String password;
    };

    // The MQTT client runs on its own task. Events are queued here and handled
    // in update(), so that only the main loop ever touches the zones.
    struct Event {
        enum class Type : uint8_t { CONNECTED, DISCONNECTED, MESSAGE } type;
        char* topic;   // heap copies owned by the event
        char* payload;
    };

    void loadConfig();
    bool saveConfig(const Config& config);
    void startClient();
    void stopClient();

    void handleMessage(const char* topic, const char* payload);
    void handleSwitchCommand(uint8_t zoneIndex, const char* payload);
    void publish(const String& topic, const String& payload);
    void publishAll();
    void publishInfo();
    void publishDiscovery();
    void publishZoneState(uint8_t zoneIndex);
    void broadcastStatus();
    String zoneListSignature() const;
    String zoneTopic(uint8_t zoneIndex) const;

    Web::WebServer& m_webServer;
    Zone::ZoneManager& m_zoneManager;
    Config m_config;
    String m_deviceId;
    String m_baseTopic;

    esp_mqtt_client_handle_t m_client{nullptr};
    QueueHandle_t m_eventQueue{nullptr};
    bool m_connected{false};
    uint32_t m_publishedRevision{0};
    String m_publishedZoneList;
    unsigned long m_lastPeriodicPublishMs{0};
};

} // namespace Mqtt
