#pragma once

#include <ArduinoJson.h>

#include "logger/Logger.hpp"
#include "scheduler/Scheduler.hpp"

namespace Zone {

LOG_NAME(zoneHandlerLogger, "ZoneHandler");

class ZoneHandler {
public:
    ZoneHandler();

    void begin(int id, int outputPin, Scheduler::Scheduler* scheduler);
    void cleanData();
    // durationMinutes of 0 uses the zone's own manual duration
    bool setRunning(bool activate, int durationMinutes = 0);
    void setManualWateringDuration(uint8_t minutes);
    void setName(const char* name);
    void setFlowRate(double flowRate);
    void setOutputPin(int pinNumber);
    void setSchedules(const JsonArrayConst &schedules);
    void loadFromJson(const JsonObjectConst& data);
    void updateUsage(uint32_t nowMs);
    void setWaterCostPerLiter(double cost);
    void setCurrentDay(int32_t day);
    // Longest run, in minutes before seasonal adjustment, that starts at this minute. 0 if none.
    int getScheduledDuration(int dayOfWeek, int minuteOfDay) const;
    int getRemainingSeconds() const;
    const std::string& getName() const { return m_zoneName; }
    double getFlowRate() const { return m_flowRate; }
    double getTotalVolume() const { return m_totalVolumeLiters; }
    double getTotalCost() const { return m_totalCost; }
    void resetUsage();
    uint8_t getManualWateringDuration() const;
    bool isActive() const;
    void setStateChangedCallback(void (*callback)(void* ctx), void* ctx);
    void activationTimerCallback(int timerId);
    JsonDocument toJson() const;

private:
    struct ScheduleEntry {
        int id{-1};
        bool enabled{false};
        int startTime{0}; // In seconds from midnight
        int duration{0}; // In minutes
        uint8_t daysOfWeekBitmask{0}; // bit 0 = Sunday, bit 1 = Monday, ..., bit 6 = Saturday
    };

    std::string m_zoneName;
    double m_flowRate{10.0}; // in liters per minute

    int m_zoneId{-1};
    int m_pinNumber{-1};
    bool m_isActive{false};
    uint8_t m_manualWateringDuration{10}; // in minutes
    double m_totalVolumeLiters{0.0};
    double m_totalCost{0.0};
    double m_waterCostPerLiter{0.0};
    int32_t m_currentDay{0};    // local day number since 1970, 0 while the clock is not set
    int32_t m_usageStartDay{0}; // day the current totals started, 0 if unknown
    uint32_t m_lastUsageSampleMs{0};

    double getAverageDaily() const;
    Scheduler::Scheduler* m_scheduler{nullptr};
    int m_timerHandler{-1};
    void (*m_stateChangedCallback)(void* ctx){nullptr};
    void* m_stateChangedCallbackCtx{nullptr};
    ScheduleEntry m_schedules[MAX_NUM_SCHEDULES_PER_ZONE]; // Support up to 5 schedules per zone
};

}; // namespace Zone