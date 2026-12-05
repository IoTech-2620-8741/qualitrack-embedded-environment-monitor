/**
 * @file MQTT.h
 * @brief Host fake of the MQTT library (256dpi/arduino-mqtt) for the Environment Monitor tests, built on the framework's fake.
 *
 * The fake of the Modest IoT Nano Framework connects with a client id only, as the framework's `MqttGatewayClient`
 * does. The node connects with a user and a password too (`EdgeMqttGateway`), so this fake adds that overload and keeps
 * the credentials it received; everything else comes from the framework's fake as it is.
 */
#ifndef ENVIRONMENT_MONITOR_TEST_MQTT_H
#define ENVIRONMENT_MONITOR_TEST_MQTT_H

#define MQTTClient FrameworkFakeMqttClient
#include_next <MQTT.h>
#undef MQTTClient

#include <string>

/** @brief The framework's fake MQTTClient, with `connect(clientId, username, password)`. */
class MQTTClient : public FrameworkFakeMqttClient {
public:
    using FrameworkFakeMqttClient::FrameworkFakeMqttClient;
    using FrameworkFakeMqttClient::connect;

    static inline std::string lastUsername;
    static inline std::string lastPassword;

    static void resetMockState() {
        FrameworkFakeMqttClient::resetMockState();
        lastUsername.clear();
        lastPassword.clear();
    }

    bool connect(const char* clientId, const char* username, const char* password) {
        lastUsername = username != nullptr ? username : "";
        lastPassword = password != nullptr ? password : "";
        return FrameworkFakeMqttClient::connect(clientId);
    }
};

#endif // ENVIRONMENT_MONITOR_TEST_MQTT_H
