#include <functional>

#include <Arduino.h>
#include <ESPmDNS.h>
#include <WiFi.h>

#include "logger/Logger.hpp"
#include "server/WebServer.hpp"
#include "zone/ZoneManager.hpp"
#include "mqtt/MqttManager.hpp"
#include "scheduler/Scheduler.hpp"

// Replace with your network credentials (or use src/secrets.h)
#include "secrets.hpp"
const char* ssid = SECRET_SSID;
const char* password = SECRET_PASSWORD;

Scheduler::Scheduler scheduler{};
Web::WebServer webServer(80);
Zone::ZoneManager zoneManager(webServer, scheduler);
Mqtt::MqttManager mqttManager(webServer, zoneManager);

LOG_NAME(mainLogger, "main");

namespace {
constexpr unsigned long WIFI_RETRY_MS = 30000;
unsigned long lastWifiAttemptMs = 0;
bool wifiWasConnected = false;
bool networkNameStarted = false;

// Answers for irrigation.local, so the page can be opened without knowing the IP
// address. Once started it follows reconnections and address changes by itself.
void startNetworkName() {
  if (networkNameStarted) {
    return;
  }
  networkNameStarted = MDNS.begin(NETWORK_NAME);
  if (!networkNameStarted) {
    LOG_ERROR_PGM(mainLogger, F("Failed to announce the network name"));
    return;
  }
  MDNS.addService("http", "tcp", 80);
  LOG_INFO(mainLogger, "Web page available at http://%s.local/", NETWORK_NAME);
}

void updateWifi() {
  const unsigned long nowMs = millis();
  const bool connected = WiFi.status() == WL_CONNECTED;

  if (connected && !wifiWasConnected) {
    LOG_INFO(mainLogger, "WiFi connected, IP address: %s", WiFi.localIP().toString().c_str());
    startNetworkName();
  } else if (!connected) {
    // Blink the status LED while offline
    digitalWrite(DEBUG_LED_PIN, (nowMs / 100) % 2 ? HIGH : LOW);
    if (wifiWasConnected) {
      lastWifiAttemptMs = nowMs;
      LOG_WARNING_PGM(mainLogger, F("WiFi connection lost"));
    } else if (nowMs - lastWifiAttemptMs >= WIFI_RETRY_MS) {
      lastWifiAttemptMs = nowMs;
      LOG_INFO_PGM(mainLogger, F("Connecting to WiFi.."));
      WiFi.disconnect();
      WiFi.begin(ssid, password);
    }
  }
  wifiWasConnected = connected;
}
} // namespace

void setup() {
    Log::begin(115200);
    pinMode(DEBUG_LED_PIN, OUTPUT);

    // Zones must work without a network, so nothing here waits for WiFi
    zoneManager.begin();

    WiFi.setHostname(NETWORK_NAME); // name shown by the router, must come before mode()
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(ssid, password);
    lastWifiAttemptMs = millis();

    scheduler.begin();
    webServer.begin();
    mqttManager.begin();
}

void loop() {
  webServer.update();
  mqttManager.update();
  scheduler.update();
  zoneManager.update();
  updateWifi();
}
