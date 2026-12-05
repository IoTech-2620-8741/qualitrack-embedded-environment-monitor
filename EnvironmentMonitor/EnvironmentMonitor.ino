/**
 * @file EnvironmentMonitor.ino
 * @brief Embedded Application of the QualiTrack Environment Monitor (ESP32 DevKit v1) on the Modest IoT Nano Framework.
 *
 * One Environment Monitor watches each environment of a pharmaceutical facility: it measures the air quality
 * (MQ-135) and the light of the room (BH1750), detects motion (PIR), shows the state of the environment on an RGB LED,
 * warns with a buzzer, and sends its readings to the QualiTrack Edge Service of the local station, which synchronizes
 * them with the cloud.
 *
 * | Story | Behavior |
 * |-------|----------|
 * | MS01 | Air quality in ppm after a 30-second calibration in clean air, classified every second |
 * | MS02 | Motion detected by interrupt |
 * | MS03 | RGB LED: blue calibrating, green NORMAL, yellow WARNING, red CRITICAL, purple sensor fault |
 * | Alarm | Intrusion alarm: while the PIR detects motion in the dark, a fire-truck siren and a blinking red LED |
 * | MS04 | One beep on WARNING and a beep every two seconds while CRITICAL |
 * | MS05 | Air quality sent when the state changes and every minute; motion sent on every change |
 * | Light | Luminosity of the room (BH1750), the moving average of its last 10 samples, sent with the air quality |
 * | Light | Motion watch: with the lights on (50 lux or more) the PIR is ignored; in the dark a motion is sent and sounds |
 * |       | the intrusion alarm until the PIR stops detecting |
 * | MS14 | Sign-in with the identifier and the API key of the node |
 * | MS15 | Air quality profile read from the Edge every five minutes and applied |
 * | MQTT | Readings published to the MQTT broker of the station, posted over HTTP when the broker does not take them |
 *
 * Everything comes from the framework (`GasSensor`, `DigitalLightIntensitySensor`, `PassiveInfraredSensor`, `RgbLed`, `Buzzer`,
 * `WiFiConnectivityDriver`, `TimeSynchronizationDriver`, `HttpGatewayClient`). The sketch only adds what the framework
 * asks an application to write: the telemetry package of a reading and the device that reacts to the events, and
 * `EdgeMqttGateway`, because the framework's `MqttGatewayClient` cannot sign in to the broker (see the README).
 *
 * Requirements: ESP32 core 3.x or 4.x, and the libraries Modest-IoT-Nano-Framework 1.3.0 (Arduino Library Manager,
 * with MQTT) and ArduinoJson 7, which reads the profile of the Edge. Copy secrets.example.h as secrets.h with the
 * values of the node.
 *
 * Circuit of report section 5.6, with an RGB LED instead of the LED ring:
 *
 * | Component | ESP32 |
 * |-----------|-------|
 * | PIR HC-SR501 output | GPIO 27 |
 * | MQ-135 analog output (2.2 kΩ / 3.3 kΩ divider) | GPIO 34 |
 * | Buzzer | GPIO 25 |
 * | RGB LED red / green / blue (220 Ω each, common cathode) | GPIO 4 / 16 / 17 |
 * | BH1750 (GY-302) SDA / SCL, ADDR not connected (address 0x23) | GPIO 21 / 22 |
 */
#include <ModestIoT.h>
#include <ArduinoJson.h> // The framework writes the readings; ArduinoJson reads the profile.
#include <HTTPClient.h>
#include <MQTT.h>
#include <WiFi.h>
#include <algorithm>
#include <cmath>
#include <ctime>
#include <initializer_list>
#include <memory>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h" // Example values, enough for Wokwi.
#endif

/** @name Pins of the circuit */
//@{
static constexpr int MOTION_PIN = 27;
static constexpr int AIR_QUALITY_PIN = 34;
static constexpr int BUZZER_PIN = 25;
static constexpr int LED_RED_PIN = 4;
static constexpr int LED_GREEN_PIN = 16;
static constexpr int LED_BLUE_PIN = 17;
// The BH1750 has no signal pin: it is on the I2C bus, on the default pins of the ESP32 (SDA 21, SCL 22). The framework's
// DigitalLightIntensitySensor starts the bus with Wire.begin() when it is created.
//@}

/** @name Routes of the QualiTrack Edge API */
//@{
static constexpr const char* SIGN_IN_ROUTE = "/api/v1/auth/sign-in";
static constexpr const char* READINGS_ROUTE = "/api/v1/monitoring/environment-readings";
static constexpr const char* CONFIGURATION_ROUTE = "/api/v1/configurations/";
//@}

/** @name Topics of the MQTT broker of the station (Edge ADR-0022) */
//@{
static constexpr const char* MQTT_TOPIC_PREFIX = "qualitrack";
static constexpr const char* READINGS_KIND = "environment-readings"; ///< The `kind` of the readings for the Edge.
//@}

/// The API key of the node as a Bearer token, which the Edge accepts (Edge ADR-0018); set by setup().
static char authorizationHeader[128];

static constexpr unsigned long SERIAL_BAUD_RATE = 115200;
static constexpr unsigned long MAIN_LOOP_DELAY_IN_MILLISECONDS = 60000;

/**
 * @brief One observation of the environment, in the JSON the Edge expects.
 *
 * It carries the air quality and the luminosity (each one only when the node has it), or the motion, with the UTC time
 * of the observation and the version of the profile applied.
 * It is sent with `HttpGatewayClient::sendRequest()`, because the Edge accepts only its own fields and
 * `sendTelemetryRecord()` would add the `timestamp` and `sequence` of the framework.
 */
class EnvironmentReading : public TelemetryPackage {
public:
    /** @param ppm Air quality, or NAN without one. @param lux Luminosity, or NAN without one. */
    static std::unique_ptr<EnvironmentReading> measurements(uint32_t observedAt, float ppm, float lux,
                                                            uint32_t profileVersion) {
        return std::unique_ptr<EnvironmentReading>(new EnvironmentReading(observedAt, ppm, lux, false, false, profileVersion));
    }

    static std::unique_ptr<EnvironmentReading> motion(uint32_t observedAt, bool detected, uint32_t profileVersion) {
        return std::unique_ptr<EnvironmentReading>(new EnvironmentReading(observedAt, NAN, NAN, true, detected, profileVersion));
    }

    void write(TelemetryWriter& writer) const override {
        char measuredAt[21];
        const time_t seconds = observedAt;
        tm utc{};
        gmtime_r(&seconds, &utc);
        strftime(measuredAt, sizeof(measuredAt), "%Y-%m-%dT%H:%M:%SZ", &utc);

        writer.field("device_id", DEVICE_ID);
        writer.field("measured_at", measuredAt); // The writer copies the text into its buffer.
        if (hasMotion) {
            writer.field("motion", motionDetected);
        } else {
            // The MQ-135 ppm is indicative; the BH1750 resolves about 1 lux. Both go with one decimal.
            if (!std::isnan(airQualityInPpm)) writer.field("air_quality", roundf(airQualityInPpm * 10.0f) / 10.0f);
            if (!std::isnan(luminosityInLux)) writer.field("luminosity", roundf(luminosityInLux * 10.0f) / 10.0f);
        }
        if (profileVersion != 0) writer.field("profile_version", static_cast<int32_t>(profileVersion));
    }

private:
    EnvironmentReading(uint32_t observedAt, float ppm, float lux, bool hasMotion, bool detected, uint32_t profileVersion)
        : observedAt(observedAt), airQualityInPpm(ppm), luminosityInLux(lux), hasMotion(hasMotion),
          motionDetected(detected), profileVersion(profileVersion) {}

    uint32_t observedAt;
    float airQualityInPpm;
    float luminosityInLux;
    bool hasMotion;
    bool motionDetected;
    uint32_t profileVersion;
};

/**
 * @brief Publishes the records of the node to the MQTT broker of the Edge station (Edge ADR-0022).
 *
 * The `MqttGatewayClient` of the framework 1.3.0 cannot be used: it builds its `MQTTClient` with the network client as
 * the only argument, which the MQTT library takes as the buffer size (the `Client` converts to `bool`, so 0 bytes while
 * it is not connected), and it connects with a client id only, while the broker refuses clients without a user and
 * a password. This gateway keeps a 1024-byte `MQTTClient` and connects as `MQTT_USERNAME`, with the `DEVICE_ID` as
 * client id, which the broker's ACL requires to publish to `qualitrack/nodes/{DEVICE_ID}/telemetry`.
 *
 * Each record is published with QoS 1 as the JSON body of its REST route plus `kind` and the `api_key` of the node,
 * since MQTT 3.1.1 has no headers. `service()` runs on the network task: it keeps the connection alive and, while the
 * broker is unreachable, tries again 5 seconds after a failure, doubling the wait up to a minute, so the network task
 * keeps posting over HTTP meanwhile. An empty broker host (the default of `MQTT_BROKER_HOST`) turns the broker off.
 */
class EdgeMqttGateway : public GatewayClient {
public:
    /// Names the `kind` of a record: the REST route of the Edge whose body the record carries.
    using KindOf = const char* (*)(const TelemetryPackage& package);

    /**
     * @param brokerHost Address of the broker, `MQTT_BROKER_HOST`; empty to post every record over HTTP.
     * @param brokerPort Port of the broker, `MQTT_BROKER_PORT`.
     */
    EdgeMqttGateway(ConnectivityDriver& wifiDriver, Client& networkClient, const char* brokerHost, uint16_t brokerPort,
                    KindOf kindOfRecord)
        : GatewayClient(wifiDriver, brokerHost), host(brokerHost), port(brokerPort), kindOf(kindOfRecord) {
        snprintf(telemetryTopic, sizeof(telemetryTopic), "%s/nodes/%s/telemetry", MQTT_TOPIC_PREFIX, DEVICE_ID);
        snprintf(commandsTopic, sizeof(commandsTopic), "%s/nodes/%s/commands", MQTT_TOPIC_PREFIX, DEVICE_ID);
        if (isEnabled()) mqtt.begin(host, port, networkClient);
        mqtt.onMessage(onCommand);
    }

    /** @return Whether the node uses a broker: its host is not empty. */
    bool isEnabled() const { return host != nullptr && host[0] != '\0'; }

    /** @return Whether the broker accepted the node and the connection is open. */
    bool isConnected() override {
        return isEnabled() && communicationTransportDriver.isConnected() && mqtt.connected();
    }

    /**
     * @brief Keeps the connection with the broker: processes its packets, or connects when the wait is over.
     * @runs_on{network}
     */
    void service() override {
        if (!isEnabled() || !communicationTransportDriver.isConnected()) return;
        if (mqtt.connected()) {
            mqtt.loop();
            return;
        }
        const unsigned long now = millis();
        if (attempted && now - lastAttemptAt < currentWait) return;
        attempted = true;
        lastAttemptAt = now;
        if (mqtt.connect(DEVICE_ID, MQTT_USERNAME, MQTT_PASSWORD)) {
            nextWait = FIRST_RETRY_DELAY_MS;
            mqtt.subscribe(commandsTopic, QOS_AT_LEAST_ONCE);
            Serial.printf("[EnvironmentMonitor] Connected to the MQTT broker at %s:%u\n", host,
                          static_cast<unsigned>(port));
            return;
        }
        Serial.printf("[EnvironmentMonitor] MQTT broker not reachable at %s:%u (error %d); next try in %lu s\n",
                      host, static_cast<unsigned>(port), static_cast<int>(mqtt.lastError()),
                      nextWait / 1000);
        currentWait = nextWait;
        nextWait = std::min(nextWait * 2, MAX_RETRY_DELAY_MS);
    }

    /**
     * @brief Publishes one record with QoS 1.
     * @return False when the broker is not connected or did not take the record: the caller posts it over HTTP.
     * @runs_on{network}
     */
    bool sendTelemetryRecord(const TelemetryPackage& package) override {
        if (!isConnected()) return false;
        JsonTelemetryWriter writer;
        writer.field("kind", kindOf(package));
        writer.field("api_key", DEVICE_API_KEY);
        package.write(writer);
        writer.finalize();
        const char* body = writer.getString();
        if (writer.hasOverflow() || body[0] == '\0') return false;
        return mqtt.publish(telemetryTopic, body, static_cast<int>(strlen(body)), false, QOS_AT_LEAST_ONCE);
    }

private:
    static constexpr int MQTT_BUFFER_SIZE = 1024;           ///< Larger than the 512 bytes of a record.
    static constexpr int QOS_AT_LEAST_ONCE = 1;
    static constexpr unsigned long FIRST_RETRY_DELAY_MS = 5000;
    static constexpr unsigned long MAX_RETRY_DELAY_MS = 60000;

    /** @brief Commands of the Edge are not used yet: the node reads its profile over HTTP. */
    static void onCommand(String& topic, String& payload) {
        Serial.printf("[EnvironmentMonitor] Command on %s not handled: %s\n", topic.c_str(), payload.c_str());
    }

    MQTTClient mqtt{MQTT_BUFFER_SIZE};
    const char* host;
    uint16_t port;
    KindOf kindOf;
    char telemetryTopic[96]{}, commandsTopic[96]{};
    bool attempted = false;
    unsigned long lastAttemptAt = 0;
    unsigned long currentWait = 0;                  ///< Wait after the last failed attempt.
    unsigned long nextWait = FIRST_RETRY_DELAY_MS;  ///< Wait after the next failed attempt.
};

/**
 * @brief Environment Monitor: reacts on the sampler task to its sensors and talks to the Edge on the network task.
 */
class EnvironmentMonitor : public Device {
public:
    EnvironmentMonitor(WiFiConnectivityDriver& wifiDriver, HttpGatewayClient& edgeGateway, EdgeMqttGateway& edgeBroker)
        : Device(SAMPLER_TICK_IN_MILLISECONDS),
          motionSensor(MOTION_PIN, this),
          airQualitySensor(AIR_QUALITY_PIN, -1, this, GasSensor::OperatingMode::RawMode),
          lightSensor(LIGHT_SENSOR_IDENTIFIER, DigitalLightIntensitySensor::DEFAULT_I2C_ADDRESS,
                      LIGHTS_ON_THRESHOLD_IN_LUX, this),
          alarmBuzzer(BUZZER_PIN, this),
          stateLed(LED_RED_PIN, LED_GREEN_PIN, LED_BLUE_PIN, false, this),
          wifi(wifiDriver),
          edge(edgeGateway),
          broker(edgeBroker)
    {
        snprintf(signInUrl, sizeof(signInUrl), "%s%s", EDGE_BASE_URL, SIGN_IN_ROUTE);
        snprintf(readingsUrl, sizeof(readingsUrl), "%s%s", EDGE_BASE_URL, READINGS_ROUTE);
        snprintf(configurationUrl, sizeof(configurationUrl), "%s%s%s", EDGE_BASE_URL, CONFIGURATION_ROUTE, DEVICE_ID);

        // MQ-135 curve, kept in the Benzene slot: Rs/R0 = 1 is about 400 ppm in clean air.
        airQualitySensor.setGasCalibrationParameters(GasSensor::GasType::Benzene, CURVE_SLOPE, CURVE_INTERCEPT);
        airQualitySensor.setTargetGas(GasSensor::GasType::Benzene);
        airQualitySensor.setFaultThreshold(SENSOR_FAULT_THRESHOLD);
        airQualitySensor.startCalibration(); // R0 is measured in the first 30 seconds: start in clean air.
        lightSensor.setFaultThreshold(SENSOR_FAULT_THRESHOLD);
        if (!lightSensor.isInitialized()) Serial.println("[EnvironmentMonitor] BH1750 not found on the I2C bus");
        showColor(RgbLed::BLUE);

        // The scheduler only accepts registrations before the engine starts.
        appendSensorToScheduler(&airQualitySensor, Sensor::MEASURE_DATA_REQUESTED_EVENT_IDENTIFIER);
        appendSensorToScheduler(&lightSensor, Sensor::MEASURE_DATA_REQUESTED_EVENT_IDENTIFIER); // One sample per second.
        appendSensorToTriggeringScheduler(&motionSensor, Sensor::MEASURE_DATA_REQUESTED_EVENT_IDENTIFIER, CHANGE);
        appendSensorToScheduler(this, EVALUATE_EVENT, AIR_QUALITY_EVALUATION_INTERVAL_MS);       // Classify the latest sample every second.
        appendSensorToScheduler(this, REPORT_EVENT, AIR_QUALITY_REPORT_INTERVAL_MS);        // Send the air quality and the light every minute.
        appendSensorToScheduler(this, ALARM_REPEAT_EVENT, CRITICAL_ALARM_REPEAT_INTERVAL_MS);   // Beep every two seconds while CRITICAL.
        appendSensorToScheduler(this, SIREN_EVENT, SIREN_STEP_INTERVAL_MS);                     // Siren steps of the intrusion alarm.
        initializeAsynchronousEngine(QUEUE_LENGTH);
        Serial.println("[EnvironmentMonitor] Calibrating the MQ-135 in clean air for 30 seconds");
    }

    ~EnvironmentMonitor() override { stopAsynchronousEngine(); }

    /** @runs_on{sampler} */
    void on(Event event) override {
        switch (event.identifier) {
            case Sensor::DATA_READ_EVENT_IDENTIFIER: finishCalibration(); break;
            case EVALUATE_EVENT:
                averageLight(lightSensor.hasValidSample() && !lightFaulted ? lightSensor.getIlluminanceInLux() : NAN);
                evaluateAirQuality();
                break;
            case REPORT_EVENT:
                retryLightSensor();
                sendMeasurements();
                break;
            case ALARM_REPEAT_EVENT:
                if (calibrated && !faulted && state == State::Critical) playTone(2000, 500);
                break;
            case SIREN_EVENT:
                if (intrusionAlarm) soundSiren();
                break;
            case PassiveInfraredSensor::MOTION_DETECTED_EVENT_IDENTIFIER: onMotion(true); break;
            case PassiveInfraredSensor::MOTION_STOPPED_EVENT_IDENTIFIER: onMotion(false); break;
            case Sensor::SENSOR_FAULT_EVENT_IDENTIFIER: onSensorFault(event.sourceId, true); break;
            case Sensor::SENSOR_RECOVERED_EVENT_IDENTIFIER: onSensorFault(event.sourceId, false); break;
            case DigitalLightIntensitySensor::LIGHT_DETECTED_EVENT_IDENTIFIER:
            case DigitalLightIntensitySensor::LIGHT_ABSENT_EVENT_IDENTIFIER:
                // The BH1750 raises one of these on its first sample after a set-up. The framework 1.3.0 replaces its
                // SENSOR_RECOVERED event with them, so a sample after a fault is the recovery.
                if (lightFaulted) onSensorFault(LIGHT_SENSOR_IDENTIFIER, false);
                armMotionWatch(event.identifier == DigitalLightIntensitySensor::LIGHT_ABSENT_EVENT_IDENTIFIER);
                break;
            default: break;
        }
    }

    /**
     * @brief Receives the air quality profile of the Edge, one limit per command, then its version.
     * @runs_on{sampler}
     */
    void handle(Command command) override {
        const float value = command.payload == NO_LIMIT ? NAN : command.payload / 10.0f;
        switch (command.identifier) {
            case SET_NORMAL_MINIMUM: pending.normalMin = value; break;
            case SET_NORMAL_MAXIMUM: pending.normalMax = value; break;
            case SET_CRITICAL_MINIMUM: pending.criticalMin = value; break;
            case SET_CRITICAL_MAXIMUM: pending.criticalMax = value; break;
            case APPLY_PROFILE:
                pending.version = static_cast<uint32_t>(command.payload);
                profile = pending;
                Serial.printf("[EnvironmentMonitor] Air quality profile version %lu applied\n",
                              static_cast<unsigned long>(profile.version));
                if (calibrated && changeState(profile.classify(lastPpm))) sendMeasurements();
                break;
            default: break;
        }
    }

protected:
    /** @runs_on{network} */
    void processQueuedTelemetryData(const TelemetryPackage* package) const override {
        if (package == nullptr) return;
        // Only the fields of the reading: serializeToBuffer() would add the envelope of the framework.
        JsonTelemetryWriter writer;
        package->write(writer);
        writer.finalize();
        const char* body = writer.getString();
        // The broker first (Edge ADR-0022); HTTP while it is unreachable or does not take the reading.
        const bool brokerWasConnected = broker.isConnected();
        if (broker.sendTelemetryRecord(*package)) return;
        if (brokerWasConnected) Serial.println("[EnvironmentMonitor] The MQTT broker did not take the reading; posting it");
        edge.setServiceEndpointUrl(readingsUrl);
        if (edge.sendRequest(HttpGatewayClient::HttpMethod::Post, body)) return;
        const int status = edge.getLastResponseStatusCode();
        if (status == 401) signedIn = false;
        Serial.printf("[EnvironmentMonitor] Reading not delivered (status %d): %s\n", status, body);
    }

    /** @runs_on{network} */
    void maintainNetworkServices() const override {
        if (!wifi.isConnected()) return;
        broker.service();
        const unsigned long now = millis();
        if (!TimeSynchronizationDriver::isSynchronized() && due(lastClockAttemptAt, now, CLOCK_SYNC_RETRY_INTERVAL_MS)) {
            // The driver marks the clock as synchronized only inside initialize(), so it is retried.
            TimeSynchronizationDriver::initialize(TIME_ZONE, NTP_SERVER);
            if (TimeSynchronizationDriver::isSynchronized()) Serial.println("[EnvironmentMonitor] Clock synchronized");
        }
        if (!signedIn && due(lastSignInAttemptAt, now, SIGN_IN_RETRY_INTERVAL_MS)) signIn();
        if (due(lastConfigurationAttemptAt, now, configurationRead ? PROFILE_REFRESH_INTERVAL_MS : PROFILE_RETRY_INTERVAL_MS)) readConfiguration();
    }

private:
    enum class State { Normal, Warning, Critical };

    /** @brief Air quality limits in ppm (NAN when a side has no limit); the cloud rule decides the state. */
    struct Profile {
        float normalMin = NAN, normalMax = 800, criticalMin = NAN, criticalMax = 1000;
        uint32_t version = 0; // 0 = default profile of the node, until the Edge hands one.

        State classify(float ppm) const {
            if (ppm < criticalMin || ppm > criticalMax) return State::Critical; // false for NAN limits
            if (ppm < normalMin || ppm > normalMax) return State::Warning;
            return State::Normal;
        }
    };

    static constexpr unsigned long SAMPLER_TICK_IN_MILLISECONDS = 100;

    /** @name Scheduler intervals (milliseconds) */
    //@{
    static constexpr unsigned long AIR_QUALITY_EVALUATION_INTERVAL_MS = 1000;
    static constexpr unsigned long AIR_QUALITY_REPORT_INTERVAL_MS = 60000;
    static constexpr unsigned long CRITICAL_ALARM_REPEAT_INTERVAL_MS = 2000;
    static constexpr unsigned long SIREN_STEP_INTERVAL_MS = 100; // One step of the siren per sampler tick.
    //@}

    /** @name Siren of the intrusion alarm: a fire-truck wail */
    //@{
    static constexpr int SIREN_LOW_FREQUENCY_HZ = 600;
    static constexpr int SIREN_HIGH_FREQUENCY_HZ = 1500;
    static constexpr unsigned int SIREN_STEPS_PER_SWEEP = 10; // The pitch rises in one second and falls in the next.
    static constexpr unsigned int SIREN_STEPS_PER_BLINK = 5;  // The red LED changes every half second.
    // Each tone ends a little before the next step: the ESP32 plays tones one after another from a queue that only
    // noTone() empties, so tones as long as a step would pile up and the siren would go on after the motion.
    static constexpr unsigned long SIREN_TONE_DURATION_MS = SIREN_STEP_INTERVAL_MS - 2;
    //@}

    /** @name Network operation intervals (milliseconds) */
    //@{
    static constexpr unsigned long CLOCK_SYNC_RETRY_INTERVAL_MS = 30000;
    static constexpr unsigned long SIGN_IN_RETRY_INTERVAL_MS = 30000;
    static constexpr unsigned long PROFILE_RETRY_INTERVAL_MS = 30000;
    static constexpr unsigned long PROFILE_REFRESH_INTERVAL_MS = 300000;
    //@}
    static constexpr uint8_t QUEUE_LENGTH = 10;
    static constexpr uint8_t SENSOR_FAULT_THRESHOLD = 3;
    static constexpr float CURVE_SLOPE = -0.36f;    // PPM = 10^((log10(Rs/R0) - 0.94) / -0.36)
    static constexpr float CURVE_INTERCEPT = 0.94f;
    static constexpr float HYSTERESIS_IN_PPM = 20;  // Margin to leave a state, so the alarm does not flicker.
    static constexpr int LIGHT_SENSOR_IDENTIFIER = 0x23; // Source of the BH1750 events (it has no signal pin).
    static constexpr size_t LIGHT_AVERAGE_WINDOW = 10;   // Light samples in the moving average, one per second.
    static constexpr float LIGHTS_ON_THRESHOLD_IN_LUX = 50; // From this light on the room is lit and the PIR is ignored.
    static constexpr int EVALUATE_EVENT = 1000, REPORT_EVENT = 1001, ALARM_REPEAT_EVENT = 1002, SIREN_EVENT = 1003;
    static constexpr int SET_NORMAL_MINIMUM = 2000, SET_NORMAL_MAXIMUM = 2001, SET_CRITICAL_MINIMUM = 2002,
                         SET_CRITICAL_MAXIMUM = 2003, APPLY_PROFILE = 2004;
    static constexpr int32_t NO_LIMIT = INT32_MIN;

    PassiveInfraredSensor motionSensor;
    GasSensor airQualitySensor;
    DigitalLightIntensitySensor lightSensor;
    Buzzer alarmBuzzer;
    RgbLed stateLed;
    WiFiConnectivityDriver& wifi;
    HttpGatewayClient& edge;
    EdgeMqttGateway& broker;
    char signInUrl[128]{}, readingsUrl[128]{}, configurationUrl[160]{};

    // Sampler task state.
    Profile profile, pending;
    State state = State::Normal;
    bool calibrated = false, faulted = false, lightFaulted = false;
    bool motionWatchArmed = true; // Armed until the BH1750 sees the lights on, and whenever it cannot see.
    bool intrusionAlarm = false;  // Sounding from a motion in the dark until the PIR stops detecting.
    unsigned int sirenStep = 0;
    float cleanAirResistance = 0, lastPpm = 0, lastLux = NAN;
    float lightSamples[LIGHT_AVERAGE_WINDOW]{};
    size_t lightSampleCount = 0, nextLightSample = 0;

    // Network task state (its hooks are const in the framework).
    mutable bool signedIn = false, configurationRead = false;
    mutable unsigned long lastClockAttemptAt = 0, lastSignInAttemptAt = 0, lastConfigurationAttemptAt = 0;

    static bool due(unsigned long& lastAttemptAt, unsigned long now, unsigned long interval) {
        if (lastAttemptAt != 0 && now - lastAttemptAt < interval) return false;
        lastAttemptAt = now == 0 ? 1 : now;
        return true;
    }

    /** @brief The first DATA_READ of the GasSensor ends the calibration; R0 comes from that same sample. */
    void finishCalibration() {
        if (calibrated || airQualitySensor.getOperatingMode() != GasSensor::OperatingMode::AccurateMode) return;
        const float resistance = airQualitySensor.getSensorResistanceInKiloOhm();
        const float ratio = airQualitySensor.getRsR0Ratio();
        if (resistance <= 0 || ratio <= 0) return;
        cleanAirResistance = resistance / ratio;
        calibrated = true;
        lastPpm = readPpm();
        Serial.printf("[EnvironmentMonitor] MQ-135 calibrated: %.1f ppm\n", lastPpm);
        changeState(profile.classify(lastPpm));
        showState();
        sendMeasurements();
    }

    /**
     * @brief Ppm of the latest sample. The GasSensor raises DATA_READ only when Rs/R0 moves by 0.05, about a fifth of
     * the ppm near the limits, so the device classifies every sample from the fresh resistance and the R0.
     */
    float readPpm() const {
        const float resistance = airQualitySensor.getSensorResistanceInKiloOhm();
        if (resistance <= 0 || cleanAirResistance <= 0) return NAN;
        return powf(10.0f, (log10f(resistance / cleanAirResistance) - CURVE_INTERCEPT) / CURVE_SLOPE);
    }

    void evaluateAirQuality() {
        if (!calibrated || faulted) return;
        const float ppm = readPpm();
        if (std::isnan(ppm)) return;
        lastPpm = ppm;
        // A worse state applies at once; a better one only when the value is HYSTERESIS_IN_PPM inside its range.
        State next = profile.classify(ppm);
        if (next < state) {
            const State withMargin = std::max(profile.classify(ppm - HYSTERESIS_IN_PPM),
                                              profile.classify(ppm + HYSTERESIS_IN_PPM));
            next = std::min(state, std::max(next, withMargin));
        }
        if (changeState(next)) sendMeasurements(); // The Edge learns about the change at once.
    }

    /**
     * @brief Keeps the moving average of the last 10 light samples, one per second, against the noise of the BH1750.
     * @param lux The latest sample, or NAN without one (the average starts again and no luminosity is sent).
     */
    void averageLight(float lux) {
        if (std::isnan(lux)) {
            lightSampleCount = nextLightSample = 0;
            lastLux = NAN;
            return;
        }
        lightSamples[nextLightSample] = lux;
        nextLightSample = (nextLightSample + 1) % LIGHT_AVERAGE_WINDOW;
        if (lightSampleCount < LIGHT_AVERAGE_WINDOW) lightSampleCount++;
        float sum = 0;
        for (size_t i = 0; i < lightSampleCount; i++) sum += lightSamples[i];
        lastLux = sum / lightSampleCount;
    }

    /**
     * @brief Sets the BH1750 up again, once a minute, while it is not answering. A sensor that was missing at start-up
     * never reads, so it would never raise the fault or the recovery events by itself.
     */
    void retryLightSensor() {
        if (lightSensor.isInitialized()) return;
        if (lightSensor.initialize()) Serial.println("[EnvironmentMonitor] BH1750 found on the I2C bus");
    }

    /** @brief The MQ-135 fault turns the LED purple; the BH1750 fault only stops sending the luminosity. */
    void onSensorFault(int sourceId, bool fault) {
        if (sourceId == LIGHT_SENSOR_IDENTIFIER) {
            if (fault == lightFaulted) return; // The recovery can arrive twice (see on()).
            lightFaulted = fault;
            if (fault) {
                averageLight(NAN);
                armMotionWatch(true); // Without the light, the room is watched as if it were dark.
                lightSensor.initialize(); // In case it was reconnected; retried every minute otherwise.
            }
            Serial.printf("[EnvironmentMonitor] BH1750 %s\n", fault ? "fault" : "recovered");
            return;
        }
        faulted = fault;
        if (fault) silenceAirQualityAlarm(); // A faulted MQ-135 must not keep the alarm sounding.
        Serial.printf("[EnvironmentMonitor] MQ-135 %s\n", fault ? "fault" : "recovered");
        showState();
    }

    bool changeState(State next) {
        if (next == state) return false;
        static const char* const NAMES[] = {"NORMAL", "WARNING", "CRITICAL"};
        Serial.printf("[EnvironmentMonitor] Air quality %.1f ppm: %s -> %s\n", lastPpm,
                      NAMES[static_cast<int>(state)], NAMES[static_cast<int>(next)]);
        state = next;
        showState();
        if (faulted) silenceAirQualityAlarm();
        else if (state == State::Warning) playTone(1000, 200);
        else if (state == State::Critical) playTone(2000, 500);
        else silenceAirQualityAlarm();
        return true;
    }

    /** @brief Shows the state of the air quality, unless the intrusion alarm holds the LED. */
    void showState() {
        if (intrusionAlarm) return; // Shown again when the alarm ends.
        if (faulted) showColor(RgbLed::PURPLE);
        else if (!calibrated) showColor(RgbLed::BLUE);
        else if (state == State::Critical) showColor(RgbLed::RED);
        else if (state == State::Warning) showColor(RgbLed::YELLOW);
        else showColor(RgbLed::GREEN);
    }

    void showColor(const RgbColor& color) {
        stateLed.setColor(color);
        stateLed.handle(RgbLed::SET_COLOR_COMMAND);
    }

    /** @brief A beep of the air quality alarm; the siren of the intrusion alarm silences them. */
    void playTone(int frequencyInHertz, unsigned long durationInMilliseconds) {
        if (intrusionAlarm) return;
        alarmBuzzer.setTone(frequencyInHertz, durationInMilliseconds);
        alarmBuzzer.handle(Buzzer::PLAY_TONE_COMMAND);
    }

    void silenceAirQualityAlarm() {
        if (!intrusionAlarm) alarmBuzzer.handle(Buzzer::TURN_OFF_COMMAND);
    }

    /**
     * @brief Sends the air quality (once the MQ-135 is calibrated and while it is not faulted) and the light average
     * (while the BH1750 answers); nothing when the node has neither. The Edge needs the UTC time of each observation,
     * so readings wait for the NTP clock.
     */
    void sendMeasurements() {
        if (!TimeSynchronizationDriver::isSynchronized()) return;
        const float ppm = calibrated && !faulted ? lastPpm : NAN; // A faulted MQ-135 must not report its stale ppm.
        if (std::isnan(ppm) && std::isnan(lastLux)) return;
        enqueueTelemetryPayload(EnvironmentReading::measurements(TimeSynchronizationDriver::getCurrentTimestamp(),
                                                                 ppm, lastLux, profile.version));
    }

    /**
     * @brief Rule of the motion watch: with the lights on, people are expected in the room, so the PIR is ignored; in
     * the dark the PIR is armed, and a motion is sent to the Edge and sounds the intrusion alarm. The light comes from
     * the BH1750 state (LIGHTS_ON_THRESHOLD_IN_LUX); with no BH1750 the PIR is armed.
     */
    void armMotionWatch(bool armed) {
        if (armed == motionWatchArmed) return;
        motionWatchArmed = armed;
        Serial.printf("[EnvironmentMonitor] Motion watch %s\n", armed ? "armed: the room is dark" : "off: the lights are on");
    }

    void onMotion(bool detected) {
        // An alarm that started in the dark goes on until the PIR stops detecting, even if the lights are turned on.
        if (!motionWatchArmed && !intrusionAlarm) {
            Serial.printf("[EnvironmentMonitor] Motion %s ignored: the lights are on\n", detected ? "detected" : "stopped");
            return;
        }
        if (detected) startIntrusionAlarm();
        else stopIntrusionAlarm();
        sendMotion(detected);
    }

    /**
     * @brief Intrusion alarm: a fire-truck siren and a blinking red LED while the PIR detects motion, loud enough for
     * the people in charge to notice that someone came in. It silences the beeps of the air quality alarm meanwhile.
     */
    void startIntrusionAlarm() {
        if (intrusionAlarm) return;
        intrusionAlarm = true;
        sirenStep = 0;
        Serial.println("[EnvironmentMonitor] Intrusion alarm: motion in the dark");
        showColor(RgbLed::RED);
        soundSiren();
    }

    void stopIntrusionAlarm() {
        if (!intrusionAlarm) return;
        intrusionAlarm = false;
        alarmBuzzer.handle(Buzzer::TURN_OFF_COMMAND);
        Serial.println("[EnvironmentMonitor] Intrusion alarm off: no more motion");
        showState(); // The LED shows the air quality again; a CRITICAL state beeps again within two seconds.
    }

    /**
     * @brief One step of the siren, every 100 ms: the pitch rises from 600 to 1500 Hz in one second and falls back in
     * the next, and the red LED turns on and off every half second.
     */
    void soundSiren() {
        const unsigned int index = sirenStep++;
        const unsigned int step = index % (2 * SIREN_STEPS_PER_SWEEP);
        const unsigned int rise = step <= SIREN_STEPS_PER_SWEEP ? step : 2 * SIREN_STEPS_PER_SWEEP - step;
        const int frequency = SIREN_LOW_FREQUENCY_HZ
                              + (SIREN_HIGH_FREQUENCY_HZ - SIREN_LOW_FREQUENCY_HZ) * static_cast<int>(rise)
                                    / static_cast<int>(SIREN_STEPS_PER_SWEEP);
        alarmBuzzer.setTone(frequency, SIREN_TONE_DURATION_MS);
        alarmBuzzer.handle(Buzzer::PLAY_TONE_COMMAND);
        if (index != 0 && index % SIREN_STEPS_PER_BLINK == 0) stateLed.handle(RgbLed::TOGGLE_LED_COMMAND);
    }

    void sendMotion(bool detected) {
        Serial.printf("[EnvironmentMonitor] Motion %s\n", detected ? "detected" : "stopped");
        if (!TimeSynchronizationDriver::isSynchronized()) return;
        enqueueTelemetryPayload(EnvironmentReading::motion(TimeSynchronizationDriver::getCurrentTimestamp(),
                                                           detected, profile.version));
    }

    /** @runs_on{network} */
    void signIn() const {
        char body[64];
        snprintf(body, sizeof(body), "{\"device_id\":\"%s\"}", DEVICE_ID);
        edge.setServiceEndpointUrl(signInUrl);
        signedIn = edge.sendRequest(HttpGatewayClient::HttpMethod::Post, body);
        const int status = edge.getLastResponseStatusCode();
        if (signedIn) Serial.printf("[EnvironmentMonitor] Edge accepted %s\n", DEVICE_ID);
        else if (status == 401) Serial.println("[EnvironmentMonitor] Edge rejected the node: check DEVICE_ID and DEVICE_API_KEY");
        else Serial.printf("[EnvironmentMonitor] Edge not reachable at %s (status %d)\n", EDGE_BASE_URL, status);
    }

    /**
     * @brief Reads the configuration of the node and hands its AIR_QUALITY limits to the sampler task.
     *
     * The `HttpGatewayClient` keeps 511 bytes of a response, and the configuration of an environment with the air
     * quality and luminosity thresholds is longer (589 bytes from an Edge in development, which indents its JSON), so
     * this request reads the body with the `HTTPClient` of the ESP32 core, as the Container Monitor does.
     * @runs_on{network}
     */
    void readConfiguration() const {
        HTTPClient http;
        http.begin(configurationUrl);
        http.addHeader("Authorization", authorizationHeader);
        const int status = http.GET();
        const String body = status == 200 ? http.getString() : String();
        http.end();
        if (status == 404) {
            Serial.println("[EnvironmentMonitor] The Edge has no profile for this node yet");
            return;
        }
        if (status != 200) {
            if (status == 401) signedIn = false;
            Serial.printf("[EnvironmentMonitor] Configuration not read (status %d)\n", status);
            return;
        }
        JsonDocument filter;
        filter["profile_version"] = true;
        for (const char* key : {"metric", "normal_min", "normal_max", "critical_min", "critical_max"}) {
            filter["thresholds"][0][key] = true;
        }
        JsonDocument configuration;
        if (deserializeJson(configuration, body.c_str(), DeserializationOption::Filter(filter))) {
            Serial.println("[EnvironmentMonitor] Configuration not understood");
            return;
        }
        const uint32_t version = configuration["profile_version"] | 0u;
        for (JsonObjectConst threshold : configuration["thresholds"].as<JsonArrayConst>()) {
            if (strcmp(threshold["metric"] | "", "AIR_QUALITY") != 0) continue;
            const float limits[] = {threshold["normal_min"] | NAN, threshold["normal_max"] | NAN,
                                    threshold["critical_min"] | NAN, threshold["critical_max"] | NAN};
            if (version == 0 || !isValidProfile(limits)) break;
            configurationRead = true;
            // The framework's hooks are const; enqueueCommand() is how the network task hands data to the sampler.
            auto* device = const_cast<EnvironmentMonitor*>(this);
            for (int i = 0; i < 4; i++) {
                const int32_t payload = std::isnan(limits[i]) ? NO_LIMIT : static_cast<int32_t>(lroundf(limits[i] * 10));
                device->enqueueCommand(device, Command{SET_NORMAL_MINIMUM + i, payload});
            }
            device->enqueueCommand(device, Command{APPLY_PROFILE, static_cast<int32_t>(version)});
            return;
        }
        Serial.println("[EnvironmentMonitor] The configuration has no valid air quality profile");
    }

    /** @brief Same rule as the cloud: complete sides, at least one, and critical limits outside the normal ones. */
    static bool isValidProfile(const float limits[4]) {
        const float normalMin = limits[0], normalMax = limits[1], criticalMin = limits[2], criticalMax = limits[3];
        if (std::isnan(normalMin) != std::isnan(criticalMin) || std::isnan(normalMax) != std::isnan(criticalMax)) return false;
        if (std::isnan(normalMin) && std::isnan(normalMax)) return false;
        if (!std::isnan(normalMin) && criticalMin >= normalMin) return false;
        if (!std::isnan(normalMax) && criticalMax <= normalMax) return false;
        return std::isnan(normalMin) || std::isnan(normalMax) || normalMin < normalMax;
    }
};

static WiFiConnectivityDriver* transportDriver = nullptr;
static HttpGatewayClient* edgeGateway = nullptr;
static WiFiClient brokerSocket; ///< TCP connection of the MQTT client, apart from the HTTP requests.
static EdgeMqttGateway* edgeBroker = nullptr;
static EnvironmentMonitor* environmentMonitor = nullptr;

/** @brief Every record of this node is a reading of the environment. */
static const char* readingsKind(const TelemetryPackage&) { return READINGS_KIND; }

void setup() {
    Serial.begin(SERIAL_BAUD_RATE);
    Serial.printf("\n[EnvironmentMonitor] %s starting\n", DEVICE_ID);

    transportDriver = new WiFiConnectivityDriver(WIFI_SSID, WIFI_PASSWORD);
    transportDriver->connect(); // The driver keeps reconnecting in the background.

    // The Edge takes the API key of the node as a Bearer token (Edge ADR-0018).
    snprintf(authorizationHeader, sizeof(authorizationHeader), "Bearer %s", DEVICE_API_KEY);
    edgeGateway = new HttpGatewayClient(*transportDriver, EDGE_BASE_URL);
    edgeGateway->setAuthorizationHeader(authorizationHeader);

    edgeBroker = new EdgeMqttGateway(*transportDriver, brokerSocket, MQTT_BROKER_HOST, MQTT_BROKER_PORT, readingsKind);
    environmentMonitor = new EnvironmentMonitor(*transportDriver, *edgeGateway, *edgeBroker);
}

void loop() {
    // The sampler and network tasks of the framework run the node; the loop only yields.
    vTaskDelay(pdMS_TO_TICKS(MAIN_LOOP_DELAY_IN_MILLISECONDS));
}
