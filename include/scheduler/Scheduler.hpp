#pragma once

#include <NTPClient.h>
#include <WiFi.h>
#include <WiFiUdp.h>

#include "logger/Logger.hpp"

namespace Scheduler {

LOG_NAME(schedulerLogger, "Scheduler");

class Scheduler {
public:
    using TimerCallback = void (*)(int timerId, void* ctx);

    Scheduler();
    void begin();
    void update();

    // Local time in seconds since 1970, or 0 while the clock is not set yet
    uint32_t getLocalEpoch() const;
    int setTimer(int seconds, TimerCallback callback, void* callerCtx);
    int getRemainingTime(int timerId) const;
    bool cancelTimer(int timerId);

private:
    void checkTimers();
    bool hasActiveTimer() const;
    void updateClock(unsigned long nowMs);
    bool retrieveTimezoneOffset(long& offsetSeconds);

    // Variables for NTP client
    const char* m_ntpServer = "pool.ntp.org";
    const int m_timeOffsetSeconds = 0;
    const int m_updatePeriod = 300000; // 5min seconds
    WiFiUDP m_ntpUDP; // must be declared before m_timeClient, which uses it
    NTPClient m_timeClient;

    // Misc variables
    unsigned long m_lastUpdate{0};
    unsigned long m_lastNtpAttemptMs{0};
    unsigned long m_lastTimezoneAttemptMs{0};
    bool m_ntpAttempted{false};
    bool m_timezoneAttempted{false};
    bool m_timezoneFetched{false};
    bool m_hasStoredTimezone{false};
    
    // Timer structure and variables
    static const int MAX_TIMERS = 10;
    struct TimerTask {
        int durationSeconds{0};
        void* ctx{nullptr};
        TimerCallback callback{nullptr};
        uint32_t startMs{0};
        uint32_t durationMs{0};
        bool active{false};
    };
    TimerTask m_timers[MAX_TIMERS];
};

}; // namespace Scheduler
