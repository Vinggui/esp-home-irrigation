#pragma once

#include <ArduinoJson.h>

#include "logger/Logger.hpp"
#include "api/WebAPITypes.hpp"
#include "ZoneHandler.hpp"
#include "contants/globals.hpp"
#include "server/WebServer.hpp"
#include "localDB/LocalDB.hpp"

namespace Zone {

LOG_NAME(zoneManagerLogger, "ZoneManager");

class ZoneManager {
public:
    ZoneManager(Web::WebServer& webServer, Scheduler::Scheduler& scheduler);
    void begin();
    void zoneStateApiHandler(const JsonDocument &request);
    bool registerZone(const JsonDocument &request);
    bool deleteZone(const JsonDocument &request);
    bool setZoneState(const JsonDocument &request);
    bool setZoneName(const JsonDocument &request);
    bool setZoneOutputPin(const JsonDocument &request);
    bool setWaterCostPerLiter(const JsonDocument &request);
    bool setSeasonalSettings(const JsonDocument &request);
    bool resetZoneUsage(const JsonDocument &request);
    bool saveSchedules(const JsonDocument &request);
    bool updateZones(const JsonDocument &request);
    void zoneStateChangedCallback();
    void buildStateSnapshot(JsonDocument &out);
    void update();

    // Used by MQTT. Call these from the main loop only.
    bool isRegistered(uint8_t zoneIndex) const;
    const ZoneHandler& getZone(uint8_t zoneIndex) const { return m_zones[zoneIndex]; }
    bool setZoneRunning(uint8_t zoneIndex, bool activate, int durationMinutes = 0);
    bool setZoneDuration(uint8_t zoneIndex, int minutes);
    bool setZoneFlowRate(uint8_t zoneIndex, double flowRate);
    // Changes every time something visible to clients changes, except running usage
    uint32_t getRevision() const { return m_revision; }

private:
    
    void SendBroadcastUpdate();
    void markChanged();
    void updateSchedules();
    void startScheduledRuns(uint32_t localMinute);
    double getSeasonalMultiplier(int month) const;
    void applyWaterCost();
    bool isPinInUse(uint8_t pin) const;
    void saveDatabase();
    void loadDatabase();

    Web::WebServer& m_webServer;
    Scheduler::Scheduler& m_scheduler;
    LocalDB::Database m_database;
    ZoneHandler m_zones[MAX_NUM_ZONES];
    uint8_t m_availableOutputPins[MAX_NUM_ZONES];
    uint8_t m_currentActiveZones[MAX_NUM_ZONES];
    double m_waterCostPerLiter{0.005};
    unsigned long m_lastBroadcastMs{0};
    bool m_seasonalSettingsEnabled{true};
    double m_springMultiplier{1.0};
    double m_summerMultiplier{1.4};
    double m_fallMultiplier{0.8};
    double m_winterMultiplier{0.4};
    bool m_needsBroadcastUpdate;
    bool m_needsDatabaseSave{false};
    uint32_t m_revision{1};
    uint32_t m_lastScheduleMinute{0};
    unsigned long m_lastDatabaseSaveMs{0};
};

}; // namespace Zone