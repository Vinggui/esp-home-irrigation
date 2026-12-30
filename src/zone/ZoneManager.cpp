#include <Arduino.h>

#include <cmath>
#include <time.h>

#include "zone/ZoneManager.hpp"
#include "scheduler/Scheduler.hpp"

namespace Zone {

namespace {
    constexpr unsigned long USAGE_SAVE_INTERVAL_MS = 5UL * 60 * 1000;
    // Covers a daylight saving jump and any moment the loop was busy
    constexpr uint32_t SCHEDULE_CATCH_UP_MINUTES = 61;
    constexpr uint32_t MAX_CLOCK_STEP_BACK_MINUTES = 120;

    double roundTo(double value, double scale) { return std::round(value * scale) / scale; }

    // Thunk to receive web server API calls and dispatch to member function
    void zoneApiReceiverCB(const JsonDocument &request, void* ctx) {
        auto *self = static_cast<Zone::ZoneManager*>(ctx);
        if (self) self->zoneStateApiHandler(request);
    }

    // Thunk to notify the manager when a zone state changes outside of an API request
    void zoneStateChangedThunk(void* ctx) {
        auto *self = static_cast<Zone::ZoneManager*>(ctx);
        if (self) self->zoneStateChangedCallback();
    }

    void zoneStateSnapshotCallback(void* ctx, JsonDocument &doc) {
        auto *self = static_cast<Zone::ZoneManager*>(ctx);
        if (self) self->buildStateSnapshot(doc);
    }
}

ZoneManager::ZoneManager(Web::WebServer& webServer, Scheduler::Scheduler& scheduler) : 
    m_webServer(webServer),
    m_scheduler(scheduler) {
    m_needsBroadcastUpdate = false;
    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        m_availableOutputPins[i] = AVAILABLE_OUTPUT_PINS[i];
        m_currentActiveZones[i] = 0;

        // Start each zone handler
        m_zones[i].begin(i, AVAILABLE_OUTPUT_PINS[i], &m_scheduler);
        m_zones[i].setStateChangedCallback(&zoneStateChangedThunk, this);
    }
    applyWaterCost();

    // Register the API callback for zone state changes
    m_webServer.registerCallback(Api::RequestType::SET_ZONE_STATE, &zoneApiReceiverCB, this);
    m_webServer.registerStateSnapshotCallback(&zoneStateSnapshotCallback, this);
}

void ZoneManager::begin() {
    if (!m_database.begin()) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Failed to initialize EEPROM database"));
        return;
    }
    loadDatabase();
}

void ZoneManager::loadDatabase() {
    JsonDocument stored;
    if (!m_database.load(stored)) {
        LOG_INFO_PGM(zoneManagerLogger, F("No valid saved configuration found"));
        return;
    }

    m_waterCostPerLiter = stored["water_cost_per_liter"] | m_waterCostPerLiter;
    m_waterCostPerLiter = roundTo(m_waterCostPerLiter, 1e6);
    applyWaterCost();
    JsonObjectConst seasonal = stored["seasonal_settings"].as<JsonObjectConst>();
    if (seasonal) {
        m_seasonalSettingsEnabled = seasonal["enabled"] | m_seasonalSettingsEnabled;
        m_springMultiplier = roundTo(seasonal["spring"]["multiplier"] | m_springMultiplier, 1000.0);
        m_summerMultiplier = roundTo(seasonal["summer"]["multiplier"] | m_summerMultiplier, 1000.0);
        m_fallMultiplier = roundTo(seasonal["fall"]["multiplier"] | m_fallMultiplier, 1000.0);
        m_winterMultiplier = roundTo(seasonal["winter"]["multiplier"] | m_winterMultiplier, 1000.0);
    }

    JsonArrayConst zones = stored["zones"].as<JsonArrayConst>();
    for (JsonObjectConst zone : zones) {
        uint8_t zoneId = zone["zone_id"] | 255;
        if (zoneId >= MAX_NUM_ZONES) {
            continue;
        }
        uint8_t outputPin = zone["pin_number"] | AVAILABLE_OUTPUT_PINS[zoneId];
        bool validOutputPin = false;
        for (uint8_t allowedPin : AVAILABLE_OUTPUT_PINS) {
            if (allowedPin == outputPin) {
                validOutputPin = true;
                break;
            }
        }
        if (!validOutputPin) {
            outputPin = AVAILABLE_OUTPUT_PINS[zoneId];
        }
        m_currentActiveZones[zoneId] = 1;
        m_zones[zoneId].loadFromJson(zone);
        if (!validOutputPin) {
            m_zones[zoneId].setOutputPin(outputPin);
        }
        m_availableOutputPins[zoneId] = outputPin;
    }
    LOG_INFO_PGM(zoneManagerLogger, F("Configuration loaded from EEPROM"));
}

void ZoneManager::saveDatabase() {
    JsonDocument snapshot;
    buildStateSnapshot(snapshot);
    // Not needed to restore the zones, and storage is limited to 4 KB
    snapshot.remove("api_data");
    snapshot.remove("gate_outputs");
    if (!m_database.save(snapshot)) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Failed to save configuration to EEPROM"));
    }
}

bool ZoneManager::registerZone(const JsonDocument &request) {
    // Search for the first available zone slot
    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (m_currentActiveZones[i] == 0) {
            m_zones[i].cleanData();
            // Another zone may have been moved to this slot's usual pin
            uint8_t pin = AVAILABLE_OUTPUT_PINS[i];
            for (uint8_t candidate : AVAILABLE_OUTPUT_PINS) {
                if (!isPinInUse(pin)) { break; }
                pin = candidate;
            }
            m_zones[i].setOutputPin(pin);
            m_availableOutputPins[i] = pin;
            m_currentActiveZones[i] = 1; // Mark this zone as active
            LOG_INFO(zoneManagerLogger, "Zone %d registered successfully", i);
            return true;
        }
    }
    LOG_ERROR_PGM(zoneManagerLogger, F("No available zones to register"));
    return false;
}

bool ZoneManager::deleteZone(const JsonDocument &request) {
    if (!request["zone"].is<uint8_t>()) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Invalid delete zone request"));
        return false;
    }

    const uint8_t zoneIndex = request["zone"];
    if (zoneIndex >= MAX_NUM_ZONES || m_currentActiveZones[zoneIndex] == 0) {
        LOG_ERROR(zoneManagerLogger, "Invalid zone number: %d", zoneIndex);
        return false;
    }

    m_zones[zoneIndex].cleanData();
    m_currentActiveZones[zoneIndex] = 0;
    m_availableOutputPins[zoneIndex] = AVAILABLE_OUTPUT_PINS[zoneIndex];
    LOG_INFO(zoneManagerLogger, "Zone %d deleted", zoneIndex);
    return true;
}

bool ZoneManager::setZoneState(const JsonDocument &request) {
    if (!request["zone"].is<uint8_t>() || !request["value"].is<bool>()) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Invalid set_zone_state request"));
        return false;
    }

    uint8_t zoneIndex = request["zone"];
    if (zoneIndex >= MAX_NUM_ZONES || m_currentActiveZones[zoneIndex] == 0) {
        LOG_ERROR(zoneManagerLogger, "Invalid zone number: %d", zoneIndex);
        return false;
    }

    bool activate = request["value"];
    if (request["duration"].is<uint8_t>()) {
        m_zones[zoneIndex].setManualWateringDuration(request["duration"]);
    }

    bool success = m_zones[zoneIndex].setRunning(activate);
    if (success) {
        LOG_INFO(zoneManagerLogger, "Zone %d activated: %s", zoneIndex, activate ? "true" : "false");
        return true;
    }

    LOG_ERROR(zoneManagerLogger, "Failed to change state for zone %d", zoneIndex);
    return false;
}

bool ZoneManager::setZoneName(const JsonDocument &request) {
    if (!request["zone"].is<uint8_t>() || !request["name"].is<const char*>()) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Invalid set_zone_name request"));
        return false;
    }

    uint8_t zoneIndex = request["zone"];
    if (zoneIndex >= MAX_NUM_ZONES || m_currentActiveZones[zoneIndex] == 0) {
        LOG_ERROR(zoneManagerLogger, "Invalid zone number: %d", zoneIndex);
        return false;
    }

    const char* newName = request["name"];
    m_zones[zoneIndex].setName(newName);
    LOG_INFO(zoneManagerLogger, "Zone %d renamed to %s", zoneIndex, newName);
    return true;
}

bool ZoneManager::setZoneOutputPin(const JsonDocument &request) {
    if (!request["zone"].is<uint8_t>() ||
        (!request["gate"].is<uint8_t>() && !request["pin"].is<uint8_t>())) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Invalid set_zone_output request"));
        return false;
    }

    uint8_t zoneIndex = request["zone"];
    uint8_t pinNumber = 0;
    if (request["gate"].is<uint8_t>()) {
        const uint8_t gate = request["gate"];
        if (gate < 1 || gate > MAX_NUM_ZONES) {
            LOG_ERROR(zoneManagerLogger, "Invalid gate number: %d", gate);
            return false;
        }
        pinNumber = AVAILABLE_OUTPUT_PINS[gate - 1];
    } else {
        pinNumber = request["pin"];
    }
    if (zoneIndex >= MAX_NUM_ZONES || m_currentActiveZones[zoneIndex] == 0) {
        LOG_ERROR(zoneManagerLogger, "Invalid zone number: %d", zoneIndex);
        return false;
    }

    bool pinInAllowedList = false;
    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (AVAILABLE_OUTPUT_PINS[i] == pinNumber) {
            pinInAllowedList = true;
            break;
        }
    }
    if (!pinInAllowedList) {
        LOG_ERROR(zoneManagerLogger, "Pin %d is not an allowed output pin", pinNumber);
        return false;
    }

    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (i == zoneIndex) {
            continue;
        }
        if (m_currentActiveZones[i] == 1 && m_availableOutputPins[i] == pinNumber) {
            LOG_ERROR(zoneManagerLogger, "Pin %d is already in use by another zone", pinNumber);
            return false;
        }
    }

    m_zones[zoneIndex].setOutputPin(pinNumber);
    m_availableOutputPins[zoneIndex] = pinNumber;
    LOG_INFO(zoneManagerLogger, "Zone %d assigned to pin %d", zoneIndex, pinNumber);
    return true;
}

bool ZoneManager::setWaterCostPerLiter(const JsonDocument &request) {
    double parsedCost = -1.0;

    if (request["cost"].is<double>() || request["cost"].is<int>()) {
        parsedCost = request["cost"].as<double>();
    } else if (request["waterCostPerLiter"].is<double>() || request["waterCostPerLiter"].is<int>()) {
        parsedCost = request["waterCostPerLiter"].as<double>();
    }

    if (parsedCost < 0.0) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Invalid water cost value"));
        return false;
    }

    m_waterCostPerLiter = roundTo(parsedCost, 1e6);
    applyWaterCost();
    LOG_INFO(zoneManagerLogger, "Water cost updated to %.4f", m_waterCostPerLiter);
    return true;
}

bool ZoneManager::setSeasonalSettings(const JsonDocument &request) {
    if (!request["settings"].is<JsonObjectConst>()) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Invalid seasonal settings payload"));
        return false;
    }

    JsonObjectConst settings = request["settings"].as<JsonObjectConst>();

    if (settings["enabled"].is<bool>()) {
        m_seasonalSettingsEnabled = settings["enabled"].as<bool>();
    }

    if (settings["spring"]["multiplier"].is<double>() || settings["spring"]["multiplier"].is<int>()) {
        m_springMultiplier = roundTo(settings["spring"]["multiplier"].as<double>(), 1000.0);
    }
    if (settings["summer"]["multiplier"].is<double>() || settings["summer"]["multiplier"].is<int>()) {
        m_summerMultiplier = roundTo(settings["summer"]["multiplier"].as<double>(), 1000.0);
    }
    if (settings["fall"]["multiplier"].is<double>() || settings["fall"]["multiplier"].is<int>()) {
        m_fallMultiplier = roundTo(settings["fall"]["multiplier"].as<double>(), 1000.0);
    }
    if (settings["winter"]["multiplier"].is<double>() || settings["winter"]["multiplier"].is<int>()) {
        m_winterMultiplier = roundTo(settings["winter"]["multiplier"].as<double>(), 1000.0);
    }

    LOG_INFO(zoneManagerLogger, "Seasonal settings updated");
    return true;
}

bool ZoneManager::resetZoneUsage(const JsonDocument &request) {
    if (!request["zone"].is<uint8_t>()) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Invalid zone reset request"));
        return false;
    }

    uint8_t zoneIndex = request["zone"];
    if (zoneIndex >= MAX_NUM_ZONES || m_currentActiveZones[zoneIndex] == 0) {
        LOG_ERROR(zoneManagerLogger, "Invalid zone number: %d", zoneIndex);
        return false;
    }

    m_zones[zoneIndex].resetUsage();
    LOG_INFO(zoneManagerLogger, "Usage reset for zone %d", zoneIndex);
    return true;
}

bool ZoneManager::saveSchedules(const JsonDocument &request) {
    if (!request["zones"].is<JsonArrayConst>()) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Schedules data is not an array"));
        return false;
    }

    JsonArrayConst zonesArray = request["zones"].as<JsonArrayConst>();
    if (zonesArray.size() > MAX_NUM_ZONES) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Too many zones in save request"));
        return false;
    }

    bool anySuccess = false;
    if (request["deleted_zones"].is<JsonArrayConst>()) {
        for (JsonVariantConst deletedZone : request["deleted_zones"].as<JsonArrayConst>()) {
            if (!deletedZone.is<uint8_t>()) {
                continue;
            }

            JsonDocument deleteRequest;
            deleteRequest["zone"] = deletedZone.as<uint8_t>();
            if (deleteZone(deleteRequest)) {
                anySuccess = true;
            }
        }
    }

    for (JsonVariantConst zoneVar : zonesArray) {
        if (!zoneVar["id"].is<uint8_t>()) {
            continue;
        }

        uint8_t zoneIndex = zoneVar["id"];
        if (zoneIndex >= MAX_NUM_ZONES || m_currentActiveZones[zoneIndex] == 0) {
            LOG_ERROR(zoneManagerLogger, "Invalid zone number: %d", zoneIndex);
            continue;
        }

        if (zoneVar["name"].is<const char*>()) {
            m_zones[zoneIndex].setName(zoneVar["name"]);
        }

        if (zoneVar["flowRate"].is<double>() || zoneVar["flowRate"].is<int>()) {
            m_zones[zoneIndex].setFlowRate(zoneVar["flowRate"].as<double>());
        }

        if (zoneVar["schedules"].is<JsonArrayConst>()) {
            m_zones[zoneIndex].setSchedules(zoneVar["schedules"].as<JsonArrayConst>());
        }

        anySuccess = true;
    }

    return anySuccess;
}

bool ZoneManager::updateZones(const JsonDocument &request) {
    if (!request["zones"].is<JsonArrayConst>()) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Zones data is not an array"));
        return false;
    }
    JsonArrayConst zonesArray = request["zones"].as<JsonArrayConst>();
    if (zonesArray.size() > MAX_NUM_ZONES) {
        LOG_ERROR_PGM(zoneManagerLogger, F("Too many zones in request"));
        return false;
    }

    bool anySuccess = false;
    for (JsonVariantConst zoneVar : zonesArray) {
        if (zoneVar["zone"].is<uint8_t>() && zoneVar["value"].is<bool>()) {
            uint8_t zoneIndex = zoneVar["zone"];
            bool activate = zoneVar["value"];
            if (zoneIndex < MAX_NUM_ZONES && m_currentActiveZones[zoneIndex] == 1) {
                if (m_zones[zoneIndex].setRunning(activate)) {
                    anySuccess = true;
                    LOG_INFO(zoneManagerLogger, "Zone %d activated: %s", zoneIndex, activate ? "true" : "false");
                }
            } else {
                LOG_ERROR(zoneManagerLogger, "Invalid zone number: %d", zoneIndex);
            }
        } else {
            LOG_ERROR_PGM(zoneManagerLogger, F("Invalid zone data in request"));
        }
    }
    return anySuccess;
}

void ZoneManager::zoneStateApiHandler(const JsonDocument &request) {
    bool response = false;
    if (request["command"] == "create_new_zone") {
        response = registerZone(request);
        if (response) { markChanged(); }
    } else if (request["command"] == "delete_zone") {
        response = deleteZone(request);
        if (response) { markChanged(); }
    } else if (request["command"] == "set_zone_state") {
        response = setZoneState(request);
        if (response) { markChanged(); }
    } else if (request["command"] == "set_zone_name") {
        response = setZoneName(request);
        if (response) { markChanged(); }
    } else if (request["command"] == "set_zone_output") {
        response = setZoneOutputPin(request);
        if (response) { markChanged(); }
    } else if (request["command"] == "set_water_cost") {
        response = setWaterCostPerLiter(request);
        if (response) {
            markChanged();
        }
    } else if (request["command"] == "set_seasonal_settings") {
        response = setSeasonalSettings(request);
        if (response) {
            markChanged();
        }
    } else if (request["command"] == "reset_zone_usage") {
        response = resetZoneUsage(request);
        if (response) {
            markChanged();
        }
    } else if (request["command"] == "save_schedules") {
        response = saveSchedules(request);
        if (response) {
            markChanged();
        }
    } else if (request["command"] == "update_zones") {
        response = updateZones(request);
        if (response) { markChanged(); }
    } else {
        LOG_ERROR_PGM(zoneManagerLogger, F("Unknown zone command"));
    }

    if (response && request["command"] != "set_zone_state" &&
        request["command"] != "update_zones") {
        m_needsDatabaseSave = true;
    }
    if (!response) {
        // Show the clients what is really stored, since their change was refused
        m_needsBroadcastUpdate = true;
    }

    JsonDocument responseDoc;
    responseDoc["api_response"] = request["command"];
    responseDoc["status"] = response;
    m_webServer.broadcastMessage(responseDoc);
}

void ZoneManager::zoneStateChangedCallback() {
    m_needsDatabaseSave = true; // Keeps the usage of a finished run across a restart
    markChanged();
}

void ZoneManager::markChanged() {
    m_needsBroadcastUpdate = true;
    ++m_revision;
}

void ZoneManager::applyWaterCost() {
    for (ZoneHandler& zone : m_zones) {
        zone.setWaterCostPerLiter(m_waterCostPerLiter);
    }
}

bool ZoneManager::isPinInUse(uint8_t pin) const {
    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (isRegistered(i) && m_availableOutputPins[i] == pin) { return true; }
    }
    return false;
}

bool ZoneManager::isRegistered(uint8_t zoneIndex) const {
    return zoneIndex < MAX_NUM_ZONES && m_currentActiveZones[zoneIndex] == 1;
}

bool ZoneManager::setZoneRunning(uint8_t zoneIndex, bool activate, int durationMinutes) {
    return isRegistered(zoneIndex) && m_zones[zoneIndex].setRunning(activate, durationMinutes);
}

bool ZoneManager::setZoneDuration(uint8_t zoneIndex, int minutes) {
    if (!isRegistered(zoneIndex) || minutes < 1 || minutes > MAX_MANUAL_MINUTES) {
        return false;
    }
    m_zones[zoneIndex].setManualWateringDuration(minutes);
    m_needsDatabaseSave = true;
    markChanged();
    return true;
}

bool ZoneManager::setZoneFlowRate(uint8_t zoneIndex, double flowRate) {
    if (!isRegistered(zoneIndex) || !(flowRate > 0.0)) {
        return false;
    }
    m_zones[zoneIndex].setFlowRate(flowRate);
    m_needsDatabaseSave = true;
    markChanged();
    return true;
}

double ZoneManager::getSeasonalMultiplier(int month) const {
    // Same months as the web page
    if (!m_seasonalSettingsEnabled) { return 1.0; }
    if (month >= 3 && month <= 5) { return m_springMultiplier; }
    if (month >= 6 && month <= 8) { return m_summerMultiplier; }
    if (month >= 9 && month <= 11) { return m_fallMultiplier; }
    return m_winterMultiplier;
}

void ZoneManager::updateSchedules() {
    const uint32_t epoch = m_scheduler.getLocalEpoch();
    if (epoch == 0) {
        return;
    }

    const uint32_t minute = epoch / 60;
    if (minute == m_lastScheduleMinute) {
        return;
    }
    for (ZoneHandler& zone : m_zones) {
        zone.setCurrentDay(epoch / 86400UL);
    }

    if (minute < m_lastScheduleMinute &&
        m_lastScheduleMinute - minute <= MAX_CLOCK_STEP_BACK_MINUTES) {
        return; // The clock went back: these minutes were already handled
    }

    uint32_t first = minute;
    if (m_lastScheduleMinute != 0 && minute > m_lastScheduleMinute &&
        minute - m_lastScheduleMinute <= SCHEDULE_CATCH_UP_MINUTES) {
        first = m_lastScheduleMinute + 1;
    }
    for (uint32_t current = first; current <= minute; ++current) {
        startScheduledRuns(current);
    }
    m_lastScheduleMinute = minute;
}

void ZoneManager::startScheduledRuns(uint32_t localMinute) {
    const time_t seconds = static_cast<time_t>(localMinute) * 60;
    struct tm local;
    gmtime_r(&seconds, &local); // the value already includes the timezone offset

    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (!isRegistered(i)) {
            continue;
        }
        const int base = m_zones[i].getScheduledDuration(local.tm_wday, local.tm_hour * 60 + local.tm_min);
        const int minutes = static_cast<int>(std::lround(base * getSeasonalMultiplier(local.tm_mon + 1)));
        if (minutes <= 0 || m_zones[i].getRemainingSeconds() >= minutes * 60) {
            continue; // Nothing due, or already running for longer
        }
        if (m_zones[i].setRunning(true, minutes)) {
            LOG_INFO(zoneManagerLogger, "Schedule started zone %d for %d minutes", i, minutes);
        }
    }
}

void ZoneManager::buildStateSnapshot(JsonDocument &out) {
    out["api_data"] = "all_zones_update";
    out["water_cost_per_liter"] = m_waterCostPerLiter;
    JsonObject seasonalSettings = out["seasonal_settings"].to<JsonObject>();
    seasonalSettings["enabled"] = m_seasonalSettingsEnabled;
    JsonObject springSettings = seasonalSettings["spring"].to<JsonObject>();
    springSettings["multiplier"] = m_springMultiplier;
    JsonObject summerSettings = seasonalSettings["summer"].to<JsonObject>();
    summerSettings["multiplier"] = m_summerMultiplier;
    JsonObject fallSettings = seasonalSettings["fall"].to<JsonObject>();
    fallSettings["multiplier"] = m_fallMultiplier;
    JsonObject winterSettings = seasonalSettings["winter"].to<JsonObject>();
    winterSettings["multiplier"] = m_winterMultiplier;
    JsonArray gateOutputs = out["gate_outputs"].to<JsonArray>();
    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        JsonObject gateOutput = gateOutputs.add<JsonObject>();
        gateOutput["gate"] = i + 1;
        gateOutput["pin"] = AVAILABLE_OUTPUT_PINS[i];
    }
    JsonArray zonesArray = out["zones"].to<JsonArray>();

    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (m_currentActiveZones[i] == 1) {
            JsonDocument zoneData = m_zones[i].toJson();
            zonesArray.add<JsonObject>(zoneData.as<JsonObject>());
        }
    }
}

void ZoneManager::SendBroadcastUpdate() {
    LOG_DEBUG_PGM(zoneManagerLogger, F("Broadcasting zones update..."));
    JsonDocument broadcastDoc;
    buildStateSnapshot(broadcastDoc);
    m_webServer.broadcastMessage(broadcastDoc);
}

void ZoneManager::update() {
    updateSchedules();

    const unsigned long nowMs = millis();
    bool anyZoneActive = false;

    for (uint8_t i = 0; i < MAX_NUM_ZONES; ++i) {
        if (m_currentActiveZones[i] == 1 && m_zones[i].isActive()) {
            anyZoneActive = true;
            m_zones[i].updateUsage(nowMs);
        }
    }

    digitalWrite(DEBUG_LED_PIN, anyZoneActive ? HIGH : LOW);

    if (m_needsDatabaseSave || (anyZoneActive && (nowMs - m_lastDatabaseSaveMs >= USAGE_SAVE_INTERVAL_MS))) {
        saveDatabase();
        m_lastDatabaseSaveMs = nowMs;
        m_needsDatabaseSave = false;
    }

    if (m_needsBroadcastUpdate || (anyZoneActive && (nowMs - m_lastBroadcastMs >= 1000))) {
        SendBroadcastUpdate();
        m_lastBroadcastMs = nowMs;
        m_needsBroadcastUpdate = false;
    }
}

} // namespace Zone
