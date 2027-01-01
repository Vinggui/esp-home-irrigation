# ESP32 irrigation controller

Firmware that turns an ESP32 into a controller for up to four watering zones. It serves its own web page, runs schedules, counts the water used, and works with [Home Assistant](https://www.home-assistant.io/) and [IAut](https://github.com/Vinggui/IAut) over MQTT.

**[Try the demo](https://vinggui.github.io/esp-home-irrigation/demo/)**, or read the [project page](https://vinggui.github.io/esp-home-irrigation/). No hardware is needed: the demo is the controller's real page with a simulated controller. To host both yourself, clone the repository and run:

```bash
python3 -m http.server 8000 -d docs
```

## Features

- Up to 4 zones, each with its own name, output and flow rate (0.1 to 50 L/min)
- Up to 5 schedules per zone, by weekday and start time, with a warning when they overlap
- Manual runs with a time limit that the controller enforces, even without Wi-Fi
- Seasonal percentages that lengthen or shorten scheduled runs
- Water used, cost and daily average per zone, estimated from the flow rate
- Settings and totals kept in flash across restarts
- Web page at `http://irrigation.local/`
- MQTT with Home Assistant discovery

## Hardware

An ESP32 development board (`esp32dev`, 4 MB flash) and a relay or driver board for the valves. The pins give 3.3 V signals and can't power a valve.

| Gate | GPIO |
| --- | --- |
| 1 | 32 |
| 2 | 33 |
| 3 | 27 |
| 4 | 14 |

A pin is high while its zone is watering, so use a relay board that switches on a high signal. GPIO 14 can pulse briefly while the ESP32 starts. GPIO 2, the built-in LED on many boards, lights while a zone is running and blinks while Wi-Fi is offline. The pins are set in `include/contants/globals.hpp`.

## Install

You need [PlatformIO](https://platformio.org/). The web page is already built, so Node.js is only needed to change it.

1. Copy the Wi-Fi settings file, then fill in your network's name and password. Git ignores the copy.

   ```bash
   cp src/secrets.example.hpp src/secrets.hpp
   ```

2. Connect the ESP32 by USB, then flash the firmware and the web page. They are two separate uploads.

   ```bash
   pio run -t upload
   pio run -t uploadfs
   ```

3. Open `http://irrigation.local/`. If your device can't find that name, use the IP address shown by your router or by `pio device monitor`.

4. Press **Add Zone**, choose its gate and flow rate, and add schedules.

A second controller on the same network takes another name, such as `irrigation-2.local`.

## Home Assistant and IAut

MQTT is off by default. Turn it on under **Settings > MQTT** and enter your broker's address.

- **Home Assistant:** with its MQTT integration on the same broker, the controller appears by itself. Each zone gets a switch, water used, time left, run time and flow rate.
- **IAut:** its MQTT driver reads the same discovery message, so zones can be turned on and off from [IAut](https://github.com/Vinggui/IAut), and the controller's page can be opened from there. Use the broker that IAut's MQTT driver is connected to. The IAut image includes one.
- **Anything else:** the topics are listed in [docs/MQTT.md](docs/MQTT.md).

## Security

The controller is meant for a home network that you trust.

- **Don't expose it to the internet or forward a port to it.** The page has no login, so anyone who can reach it can turn on the water. For access from outside, use a VPN or your home automation system.
- HTTP and MQTT are not encrypted. Wi-Fi and MQTT passwords are stored unencrypted in the ESP32's flash. The MQTT password is never sent to the web page.
- Other websites open in your browser can't send commands to the controller, because it refuses connections that come from a page other than its own.
- Never commit `src/secrets.hpp` or share a flash backup, since both contain passwords.

The controller contacts two outside services: `pool.ntp.org` for the time, and `ip-api.com` for the time zone. The second one sees your public IP address. There is no telemetry.

## Known limits

- Schedules need the time from the internet once after each start. They continue if Wi-Fi drops later. The time zone is saved.
- There is no flow meter or rain sensor, so water use is an estimate and rain doesn't skip a run.
- Saved data goes to flash every 5 minutes while watering, so a power cut can lose up to 5 minutes of usage.
- A run stops if the controller restarts, and doesn't resume.

## How it works

| Folder | Content |
| --- | --- |
| `src/zone` | Zones: outputs, runs, usage, and the commands from the web page |
| `src/scheduler` | Clock, time zone and run timers |
| `src/server` | Web server and WebSocket |
| `src/mqtt` | MQTT connection, topics and Home Assistant discovery |
| `src/localDB` | Saved settings and totals |
| `web` | Source of the web page (React, Vite), see [web/README.md](web/README.md) |
| `data` | The built web page, flashed to the controller |
| `docs` | Project page, demo and MQTT reference |

Network events arrive on separate tasks and are queued. The main loop handles them one at a time, and it is the only code that touches the zones.

## Licence

[MIT](LICENSE)
