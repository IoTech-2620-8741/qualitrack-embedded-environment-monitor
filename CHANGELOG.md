# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [2.1.0] - 2026-12-05

The node publishes its readings to the MQTT broker of the Edge station, which needs the Edge Service with the broker
(Edge ADR-0022), and posts them over HTTP as before when the broker does not take them. Add the four `MQTT_*`
settings of `secrets.example.h` to the `secrets.h` of each node, and set `MQTT_BROKER_HOST` only once the Edge is
connected to its broker.

### Added

- `EdgeMqttGateway`: the node connects to the broker with the `qualitrack-node` account and its `DEVICE_ID` as client
  id, publishes each reading with QoS 1 to `qualitrack/nodes/{DEVICE_ID}/telemetry` as the JSON of the Edge route plus
  `kind` (`environment-readings`) and its API key, and subscribes to `qualitrack/nodes/{DEVICE_ID}/commands`. While
  the broker is unreachable, or when it does not take a reading, the reading is posted over HTTP; the node tries the
  broker again after 5 seconds, doubling the wait up to a minute. The sign-in and the configuration stay on HTTP (#21).
- The `MQTT_BROKER_HOST`, `MQTT_BROKER_PORT`, `MQTT_USERNAME` and `MQTT_PASSWORD` settings. `MQTT_BROKER_HOST` is empty in
  `secrets.example.h`, which keeps the node on HTTP only: set it only once `/api/v1/health` of the Edge shows
  `mqtt.connected: true`, because before the Edge subscribes the broker discards the messages (#21).
- Host tests of the readings through the broker (`tests/EdgeMqtt`), with a fake `MQTTClient` that also connects with a
  user and a password (#21).
- The README explains why the `MqttGatewayClient` of the framework 1.3.0 cannot be used (its `MQTTClient` gets the
  network client as its buffer size, and it connects without a user and a password), the topics and the message, and
  how to test the node in Wokwi for VS Code against a local Edge and broker (#21).

## [2.0.0] - 2026-12-01

The version of the final delivery of QualiTrack. A major version by decision of the team: the firmware, the Wokwi
simulation, the readings sent to the Edge and the Edge API are the same as in 1.2.0.

### Changed

- Release: version 2.0.0 marks the final delivery of the Environment Monitor; nothing changes since 1.2.0.

## [1.2.0] - 2026-11-28

A motion in the dark now sounds an intrusion alarm, a siren and a blinking red LED, instead of a single beep, and
the node applies the profiles with luminosity thresholds. The readings sent to the Edge and the Edge API are the
same as in 1.1.0.

### Added

- Intrusion alarm: a motion in the dark sounds a fire-truck siren on the buzzer (600 to 1500 Hz and back every two
  seconds, in steps of 100 ms) and blinks the LED red every half second, until the PIR stops detecting, even if the
  lights are turned on meanwhile. Then the LED shows the air quality again. It replaces the single 3 kHz beep of a
  motion, and it silences the beeps of the air quality alarm while it sounds (#16).

### Fixed

- The node applies the profile of an environment that has luminosity thresholds. The `HttpGatewayClient` of the
  framework keeps 511 bytes of a response and that configuration is longer (589 bytes from an Edge in development), so
  the JSON was cut and the node kept its default air quality limits without a message. It now reads the configuration
  with the `HTTPClient` of the ESP32 core, as the Container Monitor does, and says on the serial monitor why a
  configuration was not applied (#15).

## [1.1.0] - 2026-11-26

The node measures the light of the room with a BH1750, watches motion only in the dark, runs on the Modest IoT Nano
Framework 1.3.0 and keeps the alarm silent while the MQ-135 is faulted. The readings now carry `luminosity`, which
needs the Edge Service 1.1.0 or later: update the Edge before this firmware.

### Added

- Light sensor BH1750 (GY-302) on the I2C bus (GPIO 21 / 22, address 0x23), read once per second with the framework's
  `DigitalLightIntensitySensor`. The node sends the average of the last 10 samples as `luminosity` in the same reading
  as the air quality. A BH1750 that fails or is missing only stops the luminosity; the node sets it up again every
  minute (#10).

- Motion watch driven by the light: with the lights on (50 lux or more) the PIR is ignored; in the dark a motion is
  sent to the Edge and beeps once. Without a working BH1750 the PIR stays armed (#10).

- BH1750 in the Wokwi circuit (`diagram.json`) with the custom chip `wokwi/bh1750.chip.*` of the Container Monitor,
  and `wokwi.toml` to simulate the node locally from VS Code or CLion (#10).

- Host tests of the light sensor (`tests/LightSensor`) (#10), and of the alarm and the readings while the MQ-135 is
  faulted (`tests/AirQualityAlarm`, `tests/EdgeReadings`) (#8).

### Changed

- The node runs on the Modest IoT Nano Framework 1.3.0 instead of 1.0.0; 1.3.0 compiles on the ESP32 cores 3.x and
  4.x. The readings write their fields with `write(TelemetryWriter&)` and are sent with a `JsonTelemetryWriter`,
  still without the envelope of the framework; numbers now carry two decimals. ArduinoJson, which the framework no
  longer brings, is included to read the profile of the Edge. `libraries.txt` pins `Modest-IoT-Nano-Framework@1.3.0`,
  because Wokwi may still resolve the bare name to 1.2.1, which does not compile on its core 3.3.12. The host tests
  and the CI build against 1.3.0 (#9).

- Motion is sent only while the room is dark (see the motion watch); before, every motion change was sent (#10).

- The readings of the air quality also carry `luminosity`, which needs the Edge Service 1.1.0 or later: an older Edge
  answers `400` to the whole reading, so update the Edge before this firmware (#10).

- While the MQ-135 is faulted, the readings carry only the luminosity; the air quality is sent again once it recovers
  (#10).

### Fixed

- While the MQ-135 is faulted the alarm is silent: the buzzer stops at the fault, a WARNING does not beep and a
  CRITICAL does not repeat, and the last air quality before the fault is not sent again. The LED stays purple until
  the MQ-135 recovers (#8).

## [1.0.0] - 2026-11-15

First stable version of the Embedded Application of the Environment Monitor, with the same behavior as 0.4.0. From
this version on, a change that breaks the readings, the sign-in or the profile read from the Edge API raises the
major version.

## [0.4.0] - 2026-11-15

### Added

- Host tests that compile the sketch with the fakes of the Modest IoT Nano Framework v1.0.0 and cover MS01–MS05, MS14
  and MS15 (`tests/run_all.sh`) (#4).

- GitHub Actions workflow that runs the host tests and compiles the sketch for the ESP32 DevKit v1 (#4).

## [0.3.0] - 2026-11-15

### Changed

- The node is one sketch, `EnvironmentMonitor.ino`, as in the examples of the Modest IoT Nano Framework: it writes only
  the `EnvironmentReading` telemetry package and the `EnvironmentMonitor` device, and takes the rest from the
  framework. It opens in the Arduino IDE with the framework installed from the Library Manager (#3).

- The node reaches the Edge with the framework's `HttpGatewayClient` and sends its API key as
  `Authorization: Bearer <key>`, which the Edge accepts since v0.4.0 (its ADR-0018). The configuration of the Edge reaches the
  sampler task through `enqueueCommand()` (#3).

### Removed

- The node's own profile, translator, telemetry packages, gateway client, device and log files (13 files), replaced by
  the sketch and the classes of the framework; the behavior of the node does not change. The node no longer calls
  `GET /api/v1/health`: the sign-in tells whether the Edge answers (#3).

## [0.2.0] - 2026-11-14

### Changed

- The framework v1.0.0 comes from the Arduino Library Manager (`Modest-IoT-Nano-Framework`), in arduino-cli and in
  Wokwi, so the Wokwi project no longer carries 28 source files of the framework and the build needs no clone of it.
  The sketch includes `<ModestIoT.h>`, as the examples of the framework do (#2).

## [0.1.0] - 2026-11-14

First version of the Embedded Application of the Environment Monitor: the stories MS01–MS05, MS14, MS15 and US66 of
the QualiTrack Report on the Modest IoT Nano Framework v1.0.0.

### Added

- Arduino sketch for the ESP32 DevKit v1 with the `EnvironmentMonitorDevice` mediator, which owns the MQ-135
  `GasSensor`, the PIR `PassiveInfraredSensor`, the `RgbLed` and the `Buzzer` and reacts to their events on the
  sampler task of the framework (MS01–MS04, US66) (#1).

- Air quality states on the RGB LED (blue while calibrating, green NORMAL, yellow WARNING, red CRITICAL, purple sensor
  fault), one beep on WARNING and a beep every two seconds while CRITICAL (MS03, MS04) (#1).

- Air quality profile with the classification rule of the cloud and a 20 ppm hysteresis to leave a state, and a
  default profile (NORMAL up to 800 ppm, WARNING up to 1000 ppm) while the Edge has none (MS15) (#1).

- `EdgeGatewayClient`, a `GatewayClient` for the QualiTrack Edge API: it sends the readings to
  `POST /api/v1/monitoring/environment-readings` with the `X-API-Key` header and the observation time in UTC from NTP,
  checks the node with `POST /api/v1/auth/sign-in`, and reads the profile from `GET /api/v1/configurations/{deviceId}`
  every five minutes (MS05, MS14, MS15) (#1).

- The air quality is sent when its state changes and every minute, and the motion on every change (MS05) (#1).

- The device classifies every air quality sample with the R0 of the calibration, because the `GasSensor` of the
  framework raises `DATA_READ` only when Rs/R0 changes by more than 0.05 (#1).

- Messages of the node on the serial monitor (`NodeLog.h`), since the framework log prints nothing on the ESP32 at
  the default debug level (#1).

- Wokwi project files (`diagram.json`, `libraries.txt`) with the circuit of report section 5.6 and an RGB LED instead
  of the LED ring, the published Wokwi project, and `secrets.example.h` with the settings of a node (#1).

- README with the build with arduino-cli and the Wokwi simulation, LICENSE.md with the QualiTrack Proprietary
  Software License, and this changelog (#1).
