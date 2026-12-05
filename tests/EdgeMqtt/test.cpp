/**
 * @file test.cpp
 * @brief Host tests of the readings the Environment Monitor publishes to the MQTT broker of the station (Edge ADR-0022).
 */
#include "../support/EnvironmentMonitorHarness.h"

namespace {

/** @brief The node connects as the node account, with its DEVICE_ID as client id, and subscribes to its commands. */
void theNodeConnectsWithItsAccountAndItsDeviceId() {
    EnvironmentMonitorHarness harness;
    harness.connectBroker();
    assert(MQTTClient::lastClientId == DEVICE_ID);
    assert(MQTTClient::lastUsername == MQTT_USERNAME);
    assert(MQTTClient::lastPassword == MQTT_PASSWORD);
    assert(MQTTClient::lastSubscribeTopic == std::string("qualitrack/nodes/") + DEVICE_ID + "/commands");
    assert(MQTTClient::lastSubscribeQos == 1);
    assert(harness.logged("Connected to the MQTT broker"));
}

/** @brief A reading goes to the telemetry topic of the node with QoS 1, with its kind and API key, and not over HTTP. */
void aReadingIsPublishedWithItsKindAndApiKey() {
    EnvironmentMonitorHarness harness;
    harness.connectBroker();
    harness.calibrateInCleanAir();
    const int postsBefore = HTTPClient::postCount;

    harness.deliverNextReading();

    assert(MQTTClient::publishCount == 1);
    assert(MQTTClient::lastTopic == std::string("qualitrack/nodes/") + DEVICE_ID + "/telemetry");
    assert(MQTTClient::lastPublishQos == 1);
    assert(!MQTTClient::lastPublishRetained);
    assert(MQTTClient::lastPayload.size() <= 512);
    const JsonDocument published = parseJson(MQTTClient::lastPayload);
    assert(published["kind"] == "environment-readings");
    assert(published["api_key"] == DEVICE_API_KEY);
    assert(published["device_id"] == DEVICE_ID);
    assert(published["measured_at"] == "2026-11-13T15:00:00Z");
    assert(std::fabs(published["air_quality"].as<float>() - 408.4f) < 0.05f);
    assert(HTTPClient::postCount == postsBefore);
}

/** @brief Without a reachable broker the reading is posted over HTTP, with the body of the Edge route only. */
void withoutTheBrokerTheReadingIsPosted() {
    EnvironmentMonitorHarness harness;
    harness.runNetworkServices(); // The broker refuses the connection.
    harness.calibrateInCleanAir();

    harness.deliverNextReading();

    assert(MQTTClient::publishCount == 0);
    assert(HTTPClient::lastUrl == std::string(EDGE_BASE_URL) + "/api/v1/monitoring/environment-readings");
    const JsonDocument posted = parseJson(HTTPClient::lastPostPayload);
    assert(posted["device_id"] == DEVICE_ID);
    assert(posted["kind"].isNull());
    assert(posted["api_key"].isNull());
    assert(harness.logged("MQTT broker not reachable"));
}

/** @brief A reading the broker does not take is posted over HTTP. */
void aReadingTheBrokerDoesNotTakeIsPosted() {
    EnvironmentMonitorHarness harness;
    harness.connectBroker();
    harness.calibrateInCleanAir();
    MQTTClient::simulatePublishFailure = true;

    harness.deliverNextReading();

    assert(MQTTClient::publishCount == 0);
    assert(HTTPClient::lastUrl == std::string(EDGE_BASE_URL) + "/api/v1/monitoring/environment-readings");
    assert(harness.logged("did not take the reading; posting it"));
}

/** @brief Without a broker the node tries again 5 s after a failure, then waits twice as long each time. */
void theNodeWaitsLongerAfterEachFailedConnection() {
    EnvironmentMonitorHarness harness;
    harness.runNetworkServices();
    assert(MQTTClient::connectAttemptCount == 1);
    harness.runNetworkServices();
    assert(MQTTClient::connectAttemptCount == 1); // Not before 5 s.

    harness.advanceMilliseconds(5000);
    harness.runNetworkServices();
    assert(MQTTClient::connectAttemptCount == 2);

    harness.advanceMilliseconds(5000);
    harness.runNetworkServices();
    assert(MQTTClient::connectAttemptCount == 2); // Now it waits 10 s.
    harness.advanceMilliseconds(5000);
    MQTTClient::simulateConnectFailure = false;
    harness.runNetworkServices();
    assert(MQTTClient::connectAttemptCount == 3);
    assert(harness.broker().isConnected());

    const int loopsBefore = MQTTClient::loopCount;
    harness.runNetworkServices();
    assert(MQTTClient::loopCount == loopsBefore + 1); // A connected node processes the packets of the broker.
}

/** @brief With an empty broker host, the default of secrets.example.h, the node never tries a broker and posts. */
void anEmptyBrokerHostKeepsTheNodeOnHttp() {
    EnvironmentMonitorHarness harness(true, "");
    MQTTClient::simulateConnectFailure = false;
    harness.runNetworkServices();
    harness.calibrateInCleanAir();

    harness.deliverNextReading();

    assert(MQTTClient::connectAttemptCount == 0);
    assert(!harness.broker().isConnected());
    assert(MQTTClient::publishCount == 0);
    assert(HTTPClient::lastUrl == std::string(EDGE_BASE_URL) + "/api/v1/monitoring/environment-readings");
    assert(!harness.logged("MQTT broker"));
}

/** @brief Without Wi-Fi the node does not try the broker. */
void withoutWiFiTheNodeDoesNotTryTheBroker() {
    EnvironmentMonitorHarness harness;
    WiFi.setStatus(WL_DISCONNECTED);
    MQTTClient::simulateConnectFailure = false;
    harness.runNetworkServices();
    assert(MQTTClient::connectAttemptCount == 0);
    assert(!harness.broker().isConnected());
}

} // namespace

int main() {
    std::printf("Running Edge MQTT tests...\n");
    RUN_TEST(theNodeConnectsWithItsAccountAndItsDeviceId);
    RUN_TEST(aReadingIsPublishedWithItsKindAndApiKey);
    RUN_TEST(withoutTheBrokerTheReadingIsPosted);
    RUN_TEST(aReadingTheBrokerDoesNotTakeIsPosted);
    RUN_TEST(theNodeWaitsLongerAfterEachFailedConnection);
    RUN_TEST(anEmptyBrokerHostKeepsTheNodeOnHttp);
    RUN_TEST(withoutWiFiTheNodeDoesNotTryTheBroker);
    return 0;
}
