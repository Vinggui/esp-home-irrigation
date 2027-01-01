#pragma once

#include <Arduino.h>

// levels: 0 - none, 1 - error, 2 - warning, 3 - info, 4 - debug
#define LOG_LEVEL 4

constexpr uint8_t MAX_NUM_ZONES = 4;
constexpr uint8_t MAX_NUM_SCHEDULES_PER_ZONE = 5;
constexpr uint8_t MAX_MANUAL_MINUTES = 240;
constexpr int MAX_RUN_MINUTES = 360; // hard limit for any run, including seasonal adjustment
constexpr size_t MAX_ZONE_NAME_LENGTH = 40;
constexpr const char* NETWORK_NAME = "irrigation"; // the web page is at http://irrigation.local/
constexpr uint8_t DEBUG_LED_PIN = 2;
constexpr uint8_t AVAILABLE_OUTPUT_PINS[MAX_NUM_ZONES] = {32, 33, 27, 14};

