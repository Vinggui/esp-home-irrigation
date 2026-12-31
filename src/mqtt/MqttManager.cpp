#include "mqtt/MqttManager.hpp"

#include <cmath>
#include <Preferences.h>
#include <WiFi.h>

namespace Mqtt {

namespace {
constexpr const char* PREFS_NAMESPACE = "mqtt";
constexpr const char* HA_STATUS_TOPIC = "homeassistant/status";
constexpr const char* FIRMWARE_VERSION = "1.1.0";
constexpr UBaseType_t EVENT_QUEUE_LENGTH = 16;
constexpr int MAX_COMMAND_LENGTH = 256;
constexpr unsigned long ACTIVE_PUBLISH_INTERVAL_MS = 10000;
constexpr int OUT_BUFFER_SIZE = 8192; // Holds a full discovery message

void clientEventThunk(void* ctx, esp_event_base_t, int32_t eventId, void* eventData) {
    static_cast<MqttManager*>(ctx)->onClientEvent(eventId, static_cast<esp_mqtt_event_handle_t>(eventData));
}

void configApiThunk(const JsonDocument& request, void* ctx) {
    static_cast<MqttManager*>(ctx)->configApiHandler(request);
}

void statusSnapshotThunk(void* ctx, JsonDocument& out) {
    static_cast<MqttManager*>(ctx)->buildStatus(out);
}

double round2(double value) { return std::round(value * 100.0) / 100.0; }
// Sent on every connection to the broker, so it follows a change of address
String homePageUrl() { return "http://" + WiFi.localIP().toString() + "/"; }
} // namespace

MqttManager::MqttManager(Web::WebServer& webServer, Zone::ZoneManager& zoneManager) :
    m_webServer(webServer),
    m_zoneManager(zoneManager) {
    m_webServer.registerCallback(Api::RequestType::SET_MQTT_CONFIG, &configApiThunk, this);
    m_webServer.registerStateSnapshotCallback(&statusSnapshotThunk, this);
}

void MqttManager::begin() {
    m_eventQueue = xQueueCreate(EVENT_QUEUE_LENGTH, sizeof(Event));
    m_deviceId = WiFi.macAddress();
    m_deviceId.replace(":", "");
    m_deviceId.toLowerCase();
    m_baseTopic = "irrigation/" + m_deviceId;
    loadConfig();
    startClient();
}

void MqttManager::loadConfig() {
    Preferences prefs;
    if (!prefs.begin(PREFS_NAMESPACE, true)) {
        return; // Never configured
    }
    m_config.enabled = prefs.getBool("enabled", false);
    m_config.host = prefs.getString("host", "");
    m_config.port = prefs.getUShort("port", 1883);
    m_config.username = prefs.getString("username", "");
    m_config.password = prefs.getString("password", "");
    prefs.end();
}

bool MqttManager::saveConfig(const Config& config) {
    Preferences prefs;
    if (!prefs.begin(PREFS_NAMESPACE, false)) {
        return false;
    }
    // Writing an empty string returns 0, so only the host is checked
    const bool saved = prefs.putBool("enabled", config.enabled) > 0 &&
                       prefs.putUShort("port", config.port) > 0 &&
                       (prefs.putString("host", config.host) > 0 || config.host.isEmpty());
    prefs.putString("username", config.username);
    prefs.putString("password", config.password);
    prefs.end();
    return saved;
}

void MqttManager::startClient() {
    if (m_client || !m_config.enabled || m_config.host.isEmpty()) {
        return;
    }

    const String availabilityTopic = m_baseTopic + "/availability";
    const String clientId = "irrigation-" + m_deviceId;

    // The client copies every string during init
    esp_mqtt_client_config_t config = {};
    config.host = m_config.host.c_str();
    config.port = m_config.port;
    config.transport = MQTT_TRANSPORT_OVER_TCP;
    config.client_id = clientId.c_str();
    if (!m_config.username.isEmpty()) {
        config.username = m_config.username.c_str();
        config.password = m_config.password.c_str();
    }
    config.lwt_topic = availabilityTopic.c_str();
    config.lwt_msg = "offline";
    config.lwt_qos = 1;
    config.lwt_retain = 1;
    config.keepalive = 30;
    config.network_timeout_ms = 5000;
    config.out_buffer_size = OUT_BUFFER_SIZE;

    m_client = esp_mqtt_client_init(&config);
    if (!m_client) {
        LOG_ERROR_PGM(mqttLogger, F("Failed to create the MQTT client"));
        return;
    }
    esp_mqtt_client_register_event(m_client, MQTT_EVENT_ANY, &clientEventThunk, this);
    if (esp_mqtt_client_start(m_client) != ESP_OK) {
        LOG_ERROR_PGM(mqttLogger, F("Failed to start the MQTT client"));
        esp_mqtt_client_destroy(m_client);
        m_client = nullptr;
    }
}

void MqttManager::stopClient() {
    if (!m_client) {
        return;
    }
    if (m_connected) {
        // A clean disconnect does not trigger the "offline" last will
        esp_mqtt_client_publish(m_client, (m_baseTopic + "/availability").c_str(), "offline", 0, 1, 1);
    }
    esp_mqtt_client_stop(m_client);
    esp_mqtt_client_destroy(m_client);
    m_client = nullptr;
    m_connected = false;

    // Commands from the old broker must not run against the new settings
    Event event;
    while (xQueueReceive(m_eventQueue, &event, 0) == pdTRUE) {
        free(event.topic);
        free(event.payload);
    }
}

void MqttManager::onClientEvent(int32_t eventId, esp_mqtt_event_handle_t event) {
    // Runs on the MQTT task: only copy and queue
    Event queued{};
    switch (eventId) {
        case MQTT_EVENT_CONNECTED:
            queued.type = Event::Type::CONNECTED;
            break;
        case MQTT_EVENT_DISCONNECTED:
            queued.type = Event::Type::DISCONNECTED;
            break;
        case MQTT_EVENT_DATA:
            if (event->topic_len <= 0 || event->data_len != event->total_data_len ||
                event->data_len > MAX_COMMAND_LENGTH) {
                return;
            }
            queued.type = Event::Type::MESSAGE;
            queued.topic = strndup(event->topic, event->topic_len);
            queued.payload = strndup(event->data_len > 0 ? event->data : "", event->data_len);
            // A retained command is an old one: running it could start watering after a restart
            if (!queued.topic || !queued.payload ||
                (event->retain && strcmp(queued.topic, HA_STATUS_TOPIC) != 0)) {
                free(queued.topic);
                free(queued.payload);
                return;
            }
            break;
        default:
            return;
    }

    // Waiting briefly is fine here; losing a connection event would not be
    if (xQueueSend(m_eventQueue, &queued, pdMS_TO_TICKS(1000)) != pdTRUE) {
        free(queued.topic);
        free(queued.payload);
    }
}

void MqttManager::update() {
    Event event;
    while (xQueueReceive(m_eventQueue, &event, 0) == pdTRUE) {
        switch (event.type) {
            case Event::Type::CONNECTED:
                LOG_INFO_PGM(mqttLogger, F("Connected to the broker"));
                m_connected = true;
                esp_mqtt_client_subscribe(m_client, (m_baseTopic + "/zone/+/set").c_str(), 1);
                esp_mqtt_client_subscribe(m_client, (m_baseTopic + "/zone/+/duration/set").c_str(), 1);
                esp_mqtt_client_subscribe(m_client, (m_baseTopic + "/zone/+/flow/set").c_str(), 1);
                esp_mqtt_client_subscribe(m_client, HA_STATUS_TOPIC, 1);
                publishAll();
                broadcastStatus();
                break;
            case Event::Type::DISCONNECTED:
                if (m_connected) {
                    LOG_WARNING_PGM(mqttLogger, F("Disconnected from the broker"));
                    m_connected = false;
                    broadcastStatus();
                }
                break;
            case Event::Type::MESSAGE:
                handleMessage(event.topic, event.payload);
                break;
        }
        free(event.topic);
        free(event.payload);
    }

    if (!m_connected) {
        return;
    }

    const unsigned long nowMs = millis();
    const uint32_t revision = m_zoneManager.getRevision();
    const bool changed = revision != m_publishedRevision;
    if (changed && zoneListSignature() != m_publishedZoneList) {
        publishAll();
        return;
    }
    const bool periodic = nowMs - m_lastPeriodicPublishMs >= ACTIVE_PUBLISH_INTERVAL_MS;
    if (changed || periodic) {
        for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
            if (m_zoneManager.isRegistered(i) && (changed || m_zoneManager.getZone(i).isActive())) {
                publishZoneState(i);
            }
        }
        m_publishedRevision = revision;
        m_lastPeriodicPublishMs = nowMs;
    }
}

void MqttManager::handleMessage(const char* topic, const char* payload) {
    if (strcmp(topic, HA_STATUS_TOPIC) == 0) {
        if (strcmp(payload, "online") == 0 && m_connected) {
            publishAll(); // Home Assistant restarted
        }
        return;
    }

    const String prefix = m_baseTopic + "/zone/";
    if (strncmp(topic, prefix.c_str(), prefix.length()) != 0) {
        return;
    }
    char* rest = nullptr;
    const long zoneNumber = strtol(topic + prefix.length(), &rest, 10);
    if (zoneNumber < 1 || zoneNumber > MAX_NUM_ZONES || !m_zoneManager.isRegistered(zoneNumber - 1)) {
        LOG_ERROR(mqttLogger, "Command for an unknown zone: %s", topic);
        return;
    }
    const uint8_t zoneIndex = zoneNumber - 1;

    bool accepted = true;
    if (strcmp(rest, "/set") == 0) {
        handleSwitchCommand(zoneIndex, payload);
    } else if (strcmp(rest, "/duration/set") == 0) {
        accepted = m_zoneManager.setZoneDuration(zoneIndex, static_cast<int>(strtod(payload, nullptr)));
    } else if (strcmp(rest, "/flow/set") == 0) {
        accepted = m_zoneManager.setZoneFlowRate(zoneIndex, strtod(payload, nullptr));
    }
    if (!accepted) {
        LOG_ERROR(mqttLogger, "Invalid value on %s: %s", topic, payload);
        publishZoneState(zoneIndex); // Puts the sender back on the real value
    }
}

void MqttManager::handleSwitchCommand(uint8_t zoneIndex, const char* payload) {
    String state = payload;
    int minutes = 0;

    state.trim();
    if (state.startsWith("{")) {
        JsonDocument command;
        if (deserializeJson(command, payload)) {
            state = "";
        } else {
            state = command["state"] | "";
            if (!command["duration_min"].isNull()) {
                minutes = command["duration_min"] | -1;
            }
        }
    }

    const bool turnOn = state.equalsIgnoreCase("ON");
    const bool turnOff = state.equalsIgnoreCase("OFF");
    const bool validDuration = minutes >= 0 && minutes <= MAX_MANUAL_MINUTES;
    if ((!turnOn && !turnOff) || !validDuration ||
        !m_zoneManager.setZoneRunning(zoneIndex, turnOn, minutes)) {
        LOG_ERROR(mqttLogger, "Command refused for zone %d: %s", zoneIndex + 1, payload);
        publishZoneState(zoneIndex);
        return;
    }
    LOG_INFO(mqttLogger, "Zone %d turned %s", zoneIndex + 1, turnOn ? "on" : "off");
}

void MqttManager::publish(const String& topic, const String& payload) {
    if (m_client && m_connected) {
        // Hands the message to the MQTT task instead of blocking on the network
        if (esp_mqtt_client_enqueue(m_client, topic.c_str(), payload.c_str(), payload.length(), 1, 1, true) < 0) {
            LOG_ERROR(mqttLogger, "Failed to publish %s", topic.c_str());
        }
    }
}

String MqttManager::zoneTopic(uint8_t zoneIndex) const {
    return m_baseTopic + "/zone/" + String(zoneIndex + 1);
}

String MqttManager::zoneListSignature() const {
    String signature;
    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (m_zoneManager.isRegistered(i)) {
            signature += String(i) + ":" + m_zoneManager.getZone(i).getName().c_str() + "\n";
        }
    }
    return signature;
}

void MqttManager::publishAll() {
    if (!m_connected) {
        return;
    }
    publishDiscovery();
    publishInfo();
    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (m_zoneManager.isRegistered(i)) {
            publishZoneState(i);
        } else {
            publish(zoneTopic(i) + "/state", ""); // Clears the state of a deleted zone
        }
    }
    publish(m_baseTopic + "/availability", "online");
    m_publishedZoneList = zoneListSignature();
    m_publishedRevision = m_zoneManager.getRevision();
    m_lastPeriodicPublishMs = millis();
}

void MqttManager::publishInfo() {
    JsonDocument doc;
    doc["id"] = m_deviceId;
    doc["firmware"] = FIRMWARE_VERSION;
    doc["ip"] = WiFi.localIP().toString();
    doc["url"] = homePageUrl();
    JsonArray zones = doc["zones"].to<JsonArray>();
    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (m_zoneManager.isRegistered(i)) {
            JsonObject zone = zones.add<JsonObject>();
            zone["number"] = i + 1;
            zone["name"] = m_zoneManager.getZone(i).getName();
        }
    }
    String payload;
    serializeJson(doc, payload);
    publish(m_baseTopic + "/info", payload);
}

void MqttManager::publishZoneState(uint8_t zoneIndex) {
    const Zone::ZoneHandler& zone = m_zoneManager.getZone(zoneIndex);
    JsonDocument doc;
    doc["name"] = zone.getName();
    doc["state"] = zone.isActive() ? "ON" : "OFF";
    doc["remaining_s"] = zone.getRemainingSeconds();
    doc["duration_min"] = zone.getManualWateringDuration();
    doc["flow_lpm"] = zone.getFlowRate();
    doc["volume_l"] = round2(zone.getTotalVolume());
    doc["cost"] = round2(zone.getTotalCost());
    String payload;
    serializeJson(doc, payload);
    publish(zoneTopic(zoneIndex) + "/state", payload);
}

void MqttManager::publishDiscovery() {
    JsonDocument doc;
    JsonObject device = doc["dev"].to<JsonObject>();
    device["ids"] = "irrigation_" + m_deviceId;
    device["name"] = "Irrigation";
    device["mdl"] = "ESP32 irrigation controller";
    device["sw"] = FIRMWARE_VERSION;
    device["configuration_url"] = homePageUrl(); // Full name, so systems without abbreviations can read it
    doc["o"]["name"] = "esp-home-irrigation";
    doc["avty_t"] = m_baseTopic + "/availability";
    JsonObject components = doc["cmps"].to<JsonObject>();

    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        const bool registered = m_zoneManager.isRegistered(i);
        const String topic = zoneTopic(i);
        const String zoneName = m_zoneManager.getZone(i).getName().c_str();
        const String key = "zone" + String(i + 1);

        // A component with only its platform removes it from Home Assistant
        auto addComponent = [&](const char* suffix, const char* platform, const char* label, const char* valueKey) {
            JsonObject component = components[key + suffix].to<JsonObject>();
            component["p"] = platform;
            if (registered) {
                component["name"] = zoneName + label;
                component["uniq_id"] = "irrigation_" + m_deviceId + "_" + key + suffix;
                component["stat_t"] = topic + "/state";
                component["val_tpl"] = String("{{ value_json.") + valueKey + " }}";
            }
            return component;
        };

        JsonObject zoneSwitch = addComponent("", "switch", "", "state");
        JsonObject volume = addComponent("_volume", "sensor", " water used", "volume_l");
        JsonObject remaining = addComponent("_remaining", "sensor", " time left", "remaining_s");
        JsonObject duration = addComponent("_duration", "number", " run time", "duration_min");
        JsonObject flow = addComponent("_flow", "number", " flow rate", "flow_lpm");
        if (!registered) {
            continue;
        }

        zoneSwitch["cmd_t"] = topic + "/set";
        zoneSwitch["ic"] = "mdi:sprinkler-variant";

        volume["dev_cla"] = "water";
        volume["unit_of_meas"] = "L";
        volume["stat_cla"] = "total_increasing";

        remaining["dev_cla"] = "duration";
        remaining["unit_of_meas"] = "s";

        duration["cmd_t"] = topic + "/duration/set";
        duration["min"] = 1;
        duration["max"] = MAX_MANUAL_MINUTES;
        duration["unit_of_meas"] = "min";
        duration["mode"] = "box";
        duration["ent_cat"] = "config";

        flow["cmd_t"] = topic + "/flow/set";
        flow["min"] = 0.1;
        flow["max"] = 50;
        flow["step"] = 0.1;
        flow["unit_of_meas"] = "L/min";
        flow["mode"] = "box";
        flow["ent_cat"] = "config";
    }

    String payload;
    serializeJson(doc, payload);
    publish("homeassistant/device/irrigation_" + m_deviceId + "/config", payload);
}

void MqttManager::configApiHandler(const JsonDocument& request) {
    Config config = m_config;
    config.enabled = request["enabled"] | config.enabled;
    config.host = request["host"] | config.host.c_str();
    config.host.trim();
    config.port = request["port"] | config.port;
    config.username = request["username"] | config.username.c_str();
    // The page never receives the password, so it only sends one when it changes
    if (request["password"].is<const char*>()) {
        config.password = request["password"].as<const char*>();
    }

    const bool valid = config.port != 0 && (!config.enabled || !config.host.isEmpty());
    const bool saved = valid && saveConfig(config);
    if (saved) {
        stopClient();
        m_config = config;
        startClient();
    } else {
        LOG_ERROR_PGM(mqttLogger, F("Invalid MQTT settings"));
    }

    JsonDocument response;
    response["api_response"] = "set_mqtt_config";
    response["status"] = saved;
    m_webServer.broadcastMessage(response);
    broadcastStatus();
}

void MqttManager::buildStatus(JsonDocument& out) const {
    out["api_data"] = "mqtt_status";
    out["enabled"] = m_config.enabled;
    out["host"] = m_config.host;
    out["port"] = m_config.port;
    out["username"] = m_config.username;
    out["has_password"] = !m_config.password.isEmpty();
    out["connected"] = m_connected;
    out["base_topic"] = m_baseTopic;
}

void MqttManager::broadcastStatus() {
    JsonDocument status;
    buildStatus(status);
    m_webServer.broadcastMessage(status);
}

} // namespace Mqtt
