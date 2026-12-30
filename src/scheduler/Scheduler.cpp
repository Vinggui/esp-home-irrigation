#include <Arduino.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>

#include "scheduler/Scheduler.hpp"

namespace Scheduler {


namespace {
constexpr unsigned long NTP_RETRY_MS = 15000;
constexpr unsigned long NTP_CHECK_MS = 60000;
constexpr unsigned long TIMEZONE_RETRY_MS = 5UL * 60 * 1000;
constexpr unsigned long TIMEZONE_REFRESH_MS = 6UL * 60 * 60 * 1000; // picks up daylight saving changes
constexpr long DEFAULT_TIMEZONE_OFFSET = -8 * 3600; // used only until a timezone is found once
constexpr uint32_t MIN_VALID_EPOCH = 1700000000UL;
constexpr uint32_t MAX_VALID_EPOCH = 2080000000UL;
constexpr const char* PREFS_NAMESPACE = "clock";
constexpr const char* PREFS_OFFSET_KEY = "tz_offset";
}

Scheduler::Scheduler() :
    m_timeClient(m_ntpUDP, m_ntpServer, m_timeOffsetSeconds, m_updatePeriod)
    {}

bool Scheduler::retrieveTimezoneOffset(long& offsetSeconds) {
    WiFiClient wifiClient;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    // Without an address in the URL the service locates the caller.
    // Note: Most free APIs have usage limits, check their terms.
    http.begin(wifiClient, "http://ip-api.com/json/?fields=status,message,timezone,offset");
    const int httpCode = http.GET();
    if (httpCode != HTTP_CODE_OK) {
        LOG_ERROR(schedulerLogger, "Failed to retrieve timezone, HTTP code: %d", httpCode);
        http.end();
        return false;
    }

    String payload = http.getString();
    http.end();

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, payload);
    if (error) {
        LOG_ERROR(schedulerLogger, "Invalid timezone response: %s", error.c_str());
        return false;
    }
    if (doc["status"] != "success" || !doc["offset"].is<long>()) {
        LOG_ERROR(schedulerLogger, "Geo location API error: %s", doc["message"] | "unknown");
        return false;
    }

    offsetSeconds = doc["offset"].as<long>();
    LOG_INFO(schedulerLogger, "Timezone retrieved as: %s", doc["timezone"] | "unknown");
    return true;
}

int Scheduler::setTimer(int seconds, TimerCallback callback, void* callerCtx) {
    if (seconds <= 0 || callback == nullptr) {
        LOG_ERROR_PGM(schedulerLogger, F("Invalid timer parameters"));
        return -1;
    }
    
    // Set a timer for the specified duration
    for (int i = 0; i < MAX_TIMERS; ++i) {
        if (!m_timers[i].active) {
            m_timers[i].durationSeconds = seconds;
            m_timers[i].ctx = callerCtx;
            m_timers[i].callback = callback;
            m_timers[i].startMs = millis();
            m_timers[i].durationMs = static_cast<uint32_t>(seconds) * 1000UL;
            m_timers[i].active = true;
            LOG_INFO(schedulerLogger, "Timer set for %d seconds", seconds);
            return i; // Return timer ID
        }
    }
    LOG_ERROR(schedulerLogger, "No available timer slots");
    return -1; // No available timer slots
}

int Scheduler::getRemainingTime(int timerId) const {
    if (timerId < 0 || timerId >= MAX_TIMERS) return -1;
    const TimerTask& timer = m_timers[timerId];
    if (!timer.active) return 0;
    const uint32_t elapsedMs = millis() - timer.startMs;
    if (elapsedMs >= timer.durationMs) {
        return 0;
    }
    return (timer.durationMs - elapsedMs) / 1000; // Return in seconds
}

bool Scheduler::cancelTimer(int timerId) {
    if (timerId < 0 || timerId >= MAX_TIMERS) return false;
    if (!m_timers[timerId].active) return false;
    m_timers[timerId].active = false;
    m_timers[timerId].callback = nullptr;
    return true;
}

bool Scheduler::hasActiveTimer() const {
    for (const TimerTask& timer : m_timers) {
        if (timer.active) return true;
    }
    return false;
}

void Scheduler::checkTimers() {
    for (int i = 0; i < MAX_TIMERS; ++i) {
        // Comparing elapsed time keeps this correct when millis() wraps around
        const uint32_t elapsedMs = millis() - m_timers[i].startMs;
        if (m_timers[i].active && elapsedMs >= m_timers[i].durationMs) {
            m_timers[i].active = false; // Deactivate timer
            if (m_timers[i].callback) m_timers[i].callback(i, m_timers[i].ctx); // Call the callback
        }
    }
}

void Scheduler::begin() {
    Preferences prefs;
    long offset = DEFAULT_TIMEZONE_OFFSET;
    if (prefs.begin(PREFS_NAMESPACE, true)) {
        m_hasStoredTimezone = prefs.isKey(PREFS_OFFSET_KEY);
        offset = prefs.getLong(PREFS_OFFSET_KEY, DEFAULT_TIMEZONE_OFFSET);
        prefs.end();
    }
    m_timeClient.setTimeOffset(offset);
    m_lastUpdate = millis();
}

uint32_t Scheduler::getLocalEpoch() const {
    if (!m_timeClient.isTimeSet() || !(m_hasStoredTimezone || m_timezoneAttempted)) {
        return 0;
    }
    const uint32_t epoch = m_timeClient.getEpochTime();
    return (epoch >= MIN_VALID_EPOCH && epoch <= MAX_VALID_EPOCH) ? epoch : 0;
}

void Scheduler::updateClock(unsigned long nowMs) {
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }

    // Both lookups block for up to a few seconds, so they are spaced out
    const unsigned long ntpInterval = m_timeClient.isTimeSet() ? NTP_CHECK_MS : NTP_RETRY_MS;
    if (!m_ntpAttempted || nowMs - m_lastNtpAttemptMs >= ntpInterval) {
        m_ntpAttempted = true;
        m_lastNtpAttemptMs = nowMs;
        m_timeClient.update();
    }

    const unsigned long timezoneInterval = m_timezoneFetched ? TIMEZONE_REFRESH_MS : TIMEZONE_RETRY_MS;
    if ((!m_timezoneAttempted || nowMs - m_lastTimezoneAttemptMs >= timezoneInterval) && !hasActiveTimer()) {
        long offset = 0;
        const bool found = retrieveTimezoneOffset(offset);
        m_timezoneAttempted = true;
        m_lastTimezoneAttemptMs = nowMs;
        m_timezoneFetched = found;
        if (found) {
            m_timeClient.setTimeOffset(offset);
            Preferences prefs;
            if (prefs.begin(PREFS_NAMESPACE, false)) {
                if (!m_hasStoredTimezone || prefs.getLong(PREFS_OFFSET_KEY, 0) != offset) {
                    prefs.putLong(PREFS_OFFSET_KEY, offset);
                }
                prefs.end();
                m_hasStoredTimezone = true;
            }
            LOG_INFO(schedulerLogger, "Timezone offset set to: %ld", offset);
        } else if (!m_hasStoredTimezone) {
            LOG_WARNING_PGM(schedulerLogger, F("Timezone unknown. Using UTC-8 as default."));
        }
    }
}

void Scheduler::update() {
    if (millis() - m_lastUpdate >= 1000) {
        m_lastUpdate = millis();
        // Timers go first so a slow network lookup can't delay closing a valve
        checkTimers();
        updateClock(m_lastUpdate);
    }
}

} // namespace Scheduler
