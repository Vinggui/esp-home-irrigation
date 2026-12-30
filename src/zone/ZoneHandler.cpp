#include <Arduino.h>

#include <cmath>

#include "api/WebAPITypes.hpp"
#include "zone/ZoneHandler.hpp"

namespace Zone {
    
namespace {
    // A gap longer than this between two samples is a clock fault, not watering
    constexpr int32_t MAX_USAGE_SAMPLE_MS = 5 * 60 * 1000;

    // thunk to dispatch back to object instance
    void zoneTimerThunk(int timerId, void* ctx) {
        auto *self = static_cast<Zone::ZoneHandler*>(ctx);
        if (self) self->activationTimerCallback(timerId);
    }
}

ZoneHandler::ZoneHandler() {
}

void ZoneHandler::begin(int id, int outputPin, Scheduler::Scheduler* scheduler) {
    m_zoneId = id;
    m_pinNumber = outputPin;
    m_scheduler = scheduler;
    pinMode(m_pinNumber, OUTPUT);
    digitalWrite(m_pinNumber, LOW);
}

void ZoneHandler::cleanData() {
    m_zoneName = "New Zone";
    m_isActive = false;
    m_manualWateringDuration = 10;
    m_totalVolumeLiters = 0.0;
    m_totalCost = 0.0;
    m_usageStartDay = 0;
    m_flowRate = 10.0;
    m_lastUsageSampleMs = 0;

    // Ensure the output is turned off and cancel any active timer
    digitalWrite(m_pinNumber, LOW);
    if (m_timerHandler >= 0 && m_scheduler) {
        m_scheduler->cancelTimer(m_timerHandler);
    }
    m_timerHandler = -1;
    
    for (int i = 0; i < MAX_NUM_SCHEDULES_PER_ZONE; ++i) {
        m_schedules[i].id = -1;
        m_schedules[i].enabled = false;
        m_schedules[i].startTime = 0;
        m_schedules[i].duration = 0;
        m_schedules[i].daysOfWeekBitmask = 0;
    }
}

JsonDocument ZoneHandler::toJson() const {
    JsonDocument doc;
    doc["zone_id"] = m_zoneId;
    doc["zone_name"] = m_zoneName;
    doc["pin_number"] = m_pinNumber;
    doc["is_active"] = m_isActive;
    doc["flow_rate"] = m_flowRate;
    doc["manual_timer"] = m_manualWateringDuration;
    
    if (m_isActive && m_timerHandler >= 0) {
        doc["active_until"] = getRemainingSeconds();
    } else {
        doc["active_until"] = 0;
    }

    JsonObject statsObject = doc["stats"].to<JsonObject>();
    statsObject["totalVolume"] = m_totalVolumeLiters;
    statsObject["totalCost"] = m_totalCost;
    statsObject["averageDaily"] = getAverageDaily();
    statsObject["sinceDay"] = m_usageStartDay;

    JsonArray schedulesArray = doc["schedules"].to<JsonArray>();
    // Add schedule data if needed
    for (int i = 0; i < MAX_NUM_SCHEDULES_PER_ZONE; ++i) {
        if (m_schedules[i].id == -1) { continue; } // Skip unused slots
        JsonDocument scheduleObj;
        scheduleObj["id"] = m_schedules[i].id;
        scheduleObj["enabled"] = m_schedules[i].enabled;
        scheduleObj["start_time"] = m_schedules[i].startTime;
        scheduleObj["duration"] = m_schedules[i].duration;

        JsonArray daysOfWeekArray = scheduleObj["days_of_week"].to<JsonArray>();
        for (int day = 0; day < 7; ++day) {
            if (m_schedules[i].daysOfWeekBitmask & (1 << day)) {
                daysOfWeekArray.add(Api::DAYS_OF_WEEK[day]);
            }
        }
        schedulesArray.add<JsonObject>(scheduleObj.as<JsonObject>());
    }

    return doc;
}

void ZoneHandler::setManualWateringDuration(uint8_t minutes) {
    if (minutes >= 1) {
        m_manualWateringDuration = minutes > MAX_MANUAL_MINUTES ? MAX_MANUAL_MINUTES : minutes;
    }
}

void ZoneHandler::setName(const char* name) {
    if (name) {
        m_zoneName = name;
        if (m_zoneName.size() > MAX_ZONE_NAME_LENGTH) {
            size_t end = MAX_ZONE_NAME_LENGTH;
            // Do not cut a UTF-8 character in half
            while (end > 0 && (static_cast<uint8_t>(m_zoneName[end]) & 0xC0) == 0x80) { --end; }
            m_zoneName.resize(end);
        }
    }
}

void ZoneHandler::setFlowRate(double flowRate) {
    // Rounding also removes the float noise that JSON parsing adds (0.6 -> 0.60000002)
    const double rounded = std::round(flowRate * 100.0) / 100.0;
    if (rounded > 0.0) {
        m_flowRate = rounded;
    }
}

void ZoneHandler::setOutputPin(int pinNumber) {
    if (pinNumber < 0) {
        return;
    }

    if (m_pinNumber >= 0) {
        digitalWrite(m_pinNumber, LOW);
    }

    m_pinNumber = pinNumber;
    pinMode(m_pinNumber, OUTPUT);
    digitalWrite(m_pinNumber, m_isActive ? HIGH : LOW);
}

void ZoneHandler::setSchedules(const JsonArrayConst &schedules) {
    for (int i = 0; i < MAX_NUM_SCHEDULES_PER_ZONE; ++i) {
        m_schedules[i].id = -1;
        m_schedules[i].enabled = false;
        m_schedules[i].startTime = 0;
        m_schedules[i].duration = 0;
        m_schedules[i].daysOfWeekBitmask = 0;
    }

    int index = 0;
    for (JsonVariantConst scheduleVar : schedules) {
        if (index >= MAX_NUM_SCHEDULES_PER_ZONE) {
            break;
        }

        ScheduleEntry &entry = m_schedules[index];
        entry.id = index;
        entry.enabled = scheduleVar["enabled"].as<bool>();

        if (scheduleVar["startTime"].is<const char*>()) {
            const char* value = scheduleVar["startTime"].as<const char*>();
            int hours = 0;
            int minutes = 0;
            if (sscanf(value, "%d:%d", &hours, &minutes) == 2) {
                entry.startTime = hours * 3600 + minutes * 60;
            }
        } else if (scheduleVar["start_time"].is<const char*>()) {
            const char* value = scheduleVar["start_time"].as<const char*>();
            int hours = 0;
            int minutes = 0;
            if (sscanf(value, "%d:%d", &hours, &minutes) == 2) {
                entry.startTime = hours * 3600 + minutes * 60;
            }
        } else if (scheduleVar["start_time"].is<int>()) {
            entry.startTime = scheduleVar["start_time"].as<int>();
        } else if (scheduleVar["startTime"].is<int>()) {
            entry.startTime = scheduleVar["startTime"].as<int>();
        }

        if (scheduleVar["duration"].is<int>()) {
            entry.duration = scheduleVar["duration"].as<int>();
        }

        entry.daysOfWeekBitmask = 0;
        if (scheduleVar["days"].is<JsonArrayConst>()) {
            JsonArrayConst daysArray = scheduleVar["days"].as<JsonArrayConst>();
            for (JsonVariantConst dayVar : daysArray) {
                const char* day = dayVar | "";
                for (int dayIndex = 0; dayIndex < 7; ++dayIndex) {
                    if (strcmp(day, Api::DAYS_OF_WEEK[dayIndex]) == 0) {
                        entry.daysOfWeekBitmask |= (1 << dayIndex);
                        break;
                    }
                }
            }
        } else if (scheduleVar["days_of_week"].is<JsonArrayConst>()) {
            JsonArrayConst daysArray = scheduleVar["days_of_week"].as<JsonArrayConst>();
            for (JsonVariantConst dayVar : daysArray) {
                const char* day = dayVar | "";
                for (int dayIndex = 0; dayIndex < 7; ++dayIndex) {
                    if (strcmp(day, Api::DAYS_OF_WEEK[dayIndex]) == 0) {
                        entry.daysOfWeekBitmask |= (1 << dayIndex);
                        break;
                    }
                }
            }
        }

        ++index;
    }
}

void ZoneHandler::loadFromJson(const JsonObjectConst& data) {
    if (data["zone_name"].is<const char*>()) {
        setName(data["zone_name"]);
    }
    if (data["pin_number"].is<int>()) {
        setOutputPin(data["pin_number"]);
    }
    if (data["flow_rate"].is<double>() || data["flow_rate"].is<int>()) {
        setFlowRate(data["flow_rate"].as<double>());
    }
    if (data["manual_timer"].is<uint8_t>()) {
        setManualWateringDuration(data["manual_timer"]);
    }
    if (data["schedules"].is<JsonArrayConst>()) {
        setSchedules(data["schedules"].as<JsonArrayConst>());
    }

    JsonObjectConst stats = data["stats"].as<JsonObjectConst>();
    if (stats) {
        m_totalVolumeLiters = stats["totalVolume"] | 0.0;
        m_totalCost = stats["totalCost"] | 0.0;
        m_usageStartDay = stats["sinceDay"] | 0;
    }
    m_isActive = false;
    m_timerHandler = -1;
    m_lastUsageSampleMs = 0;
}

void ZoneHandler::updateUsage(uint32_t nowMs) {
    if (!m_isActive) {
        return;
    }

    if (m_lastUsageSampleMs == 0) {
        m_lastUsageSampleMs = nowMs;
        return;
    }

    // Signed, so a sample that is older than the last one can't wrap into weeks of watering
    const int32_t elapsedMs = static_cast<int32_t>(nowMs - m_lastUsageSampleMs);
    if (elapsedMs <= 0) {
        return;
    }
    m_lastUsageSampleMs = nowMs;
    if (elapsedMs > MAX_USAGE_SAMPLE_MS) {
        LOG_ERROR_PGM(zoneHandlerLogger, F("Ignoring implausible usage sample"));
        return;
    }

    const double addedVolume = m_flowRate * (elapsedMs / 60000.0);
    m_totalVolumeLiters += addedVolume;
    m_totalCost += addedVolume * m_waterCostPerLiter;
}

void ZoneHandler::setWaterCostPerLiter(double cost) {
    m_waterCostPerLiter = cost;
}

void ZoneHandler::setCurrentDay(int32_t day) {
    m_currentDay = day;
    if (m_usageStartDay == 0 && m_totalVolumeLiters > 0.0) {
        m_usageStartDay = day;
    }
}

double ZoneHandler::getAverageDaily() const {
    int32_t days = 1;
    if (m_usageStartDay > 0 && m_currentDay > m_usageStartDay) {
        days = m_currentDay - m_usageStartDay + 1;
    }
    return m_totalVolumeLiters / days;
}

int ZoneHandler::getScheduledDuration(int dayOfWeek, int minuteOfDay) const {
    int longest = 0;
    for (const ScheduleEntry& entry : m_schedules) {
        if (entry.id != -1 && entry.enabled &&
            (entry.daysOfWeekBitmask & (1 << dayOfWeek)) &&
            entry.startTime / 60 == minuteOfDay && entry.duration > longest) {
            longest = entry.duration;
        }
    }
    return longest;
}

int ZoneHandler::getRemainingSeconds() const {
    if (!m_isActive || m_timerHandler < 0 || !m_scheduler) {
        return 0;
    }
    return m_scheduler->getRemainingTime(m_timerHandler);
}

void ZoneHandler::resetUsage() {
    m_totalVolumeLiters = 0.0;
    m_totalCost = 0.0;
    m_usageStartDay = 0;
    m_lastUsageSampleMs = 0;
}

uint8_t ZoneHandler::getManualWateringDuration() const {
    return m_manualWateringDuration;
}

bool ZoneHandler::isActive() const {
    return m_isActive;
}

void ZoneHandler::setStateChangedCallback(void (*callback)(void* ctx), void* ctx) {
    m_stateChangedCallback = callback;
    m_stateChangedCallbackCtx = ctx;
}

void ZoneHandler::activationTimerCallback(int timerId) {
    if (timerId != m_timerHandler) {
        LOG_ERROR_PGM(zoneHandlerLogger, F("Mismatched timer ID in callback"));
        return;
    }
    LOG_INFO(zoneHandlerLogger, "Activation timer %d callback triggered", timerId);
    updateUsage(millis());
    m_isActive = false;
    digitalWrite(m_pinNumber, LOW);
    m_timerHandler = -1;
    m_lastUsageSampleMs = 0;
    if (m_stateChangedCallback) {
        m_stateChangedCallback(m_stateChangedCallbackCtx);
    }
}

bool ZoneHandler::setRunning(bool activate, int durationMinutes) {
    if (!m_scheduler) {
        LOG_ERROR_PGM(zoneHandlerLogger, F("Scheduler unavailable"));
        return false;
    }

    if (!activate) {
        updateUsage(millis());
        m_isActive = false;
        digitalWrite(m_pinNumber, LOW);
        if (m_timerHandler >= 0) {
            m_scheduler->cancelTimer(m_timerHandler);
            m_timerHandler = -1;
        }
        m_lastUsageSampleMs = 0;
        if (m_stateChangedCallback) {
            m_stateChangedCallback(m_stateChangedCallbackCtx);
        }
        return true;
    }

    int minutes = durationMinutes > 0 ? durationMinutes : m_manualWateringDuration;
    if (minutes > MAX_RUN_MINUTES) {
        minutes = MAX_RUN_MINUTES;
    }

    // Count the water of a run that is being restarted
    updateUsage(millis());
    if (m_timerHandler >= 0) {
        m_scheduler->cancelTimer(m_timerHandler);
        m_timerHandler = -1;
    }

    // Get the timer first, so a valve is never open without one
    const int newTimer = m_scheduler->setTimer(minutes * 60, &zoneTimerThunk, this);
    if (newTimer < 0) {
        LOG_ERROR_PGM(zoneHandlerLogger, F("Failed to set activation timer"));
        digitalWrite(m_pinNumber, LOW);
        m_isActive = false;
        return false;
    }
    m_timerHandler = newTimer;
    m_isActive = true;
    m_lastUsageSampleMs = millis();
    digitalWrite(m_pinNumber, HIGH);
    if (m_stateChangedCallback) {
        m_stateChangedCallback(m_stateChangedCallbackCtx);
    }
    return true;
}

} // namespace Zone
