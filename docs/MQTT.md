# MQTT

MQTT is off by default. Turn it on under **Settings > MQTT** in the controller's web page and enter the broker address. The same card shows whether the controller is connected.

## Topics

`<id>` is the controller's MAC address in lowercase without colons. `<n>` is the zone number, from 1 to 4.

| Topic | Direction | Content |
| --- | --- | --- |
| `irrigation/<id>/availability` | out, retained | `online` or `offline` |
| `irrigation/<id>/info` | out, retained | JSON: `id`, `firmware`, `ip`, `url` of the web page, and `zones` with `number` and `name` |
| `irrigation/<id>/zone/<n>/state` | out, retained | JSON, see below. Empty when the zone is deleted. |
| `irrigation/<id>/zone/<n>/set` | in | `ON`, `OFF`, or JSON, see below |
| `irrigation/<id>/zone/<n>/duration/set` | in | Default run time in whole minutes, 1 to 240 |
| `irrigation/<id>/zone/<n>/flow/set` | in | Flow rate in L/min, above 0 |

### Zone state

```json
{"name":"Front lawn","state":"ON","remaining_s":540,"duration_min":10,"flow_lpm":0.6,"volume_l":123.4,"cost":0.62}
```

It is published after every change, and every 10 seconds while the zone is running.

### Turning a zone on or off

`ON` runs the zone for its default run time. To choose the time for one run, send JSON:

```json
{"state":"ON","duration_min":15}
```

- Every run has a time limit, which the controller enforces even if Wi-Fi or the broker goes down.
- Send commands without the retain flag. Retained commands are ignored, so that an old `ON` can't start watering after a restart.
- After a refused command, the controller publishes the zone's real state again.

## Home Assistant

With Home Assistant's MQTT integration on the same broker, the controller appears by itself as a device named **Irrigation**. Each zone has a switch, water used, time left, run time and flow rate.

The discovery message, on `homeassistant/device/irrigation_<id>/config`, gives the controller's web page as `configuration_url` under `dev`. Home Assistant shows it as the **Visit** link on the device page. The address is sent again on every connection to the broker, so it follows a change of IP address.

## Other systems

Subscribe to `irrigation/+/info` to find controllers and their zones, then use the topics above. Nothing in them depends on Home Assistant.
