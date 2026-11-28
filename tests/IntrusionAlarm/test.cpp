/**
 * @file test.cpp
 * @brief Host tests of the intrusion alarm of the Environment Monitor: a motion in the dark sounds a fire-truck siren
 * and blinks the LED red until the PIR stops detecting.
 */
#include "../support/EnvironmentMonitorHarness.h"

namespace {

/** @brief A calibrated node in a dark room, with no reading left in the queue. */
void calibrateInTheDark(EnvironmentMonitorHarness& harness) {
    harness.setLuminosityInLux(5);
    harness.calibrateInCleanAir();
    harness.takeSentReadings();
}

/** @brief The siren rises from 600 to 1500 Hz in one second and falls back in the next, in steps of 100 ms. */
void theSirenWailsLikeAFireTruck() {
    EnvironmentMonitorHarness harness;
    calibrateInTheDark(harness);

    harness.setMotion(true);
    assert(harness.logged("Intrusion alarm: motion in the dark"));
    std::vector<int> frequencies{fakeToneCall.frequency};
    for (int step = 1; step <= 20; step++) {
        harness.advanceMilliseconds(100);
        assert(fakeToneCall.pin == BUZZER_PIN);
        assert(fakeToneCall.duration == 98); // A little shorter than a step, so the tones never pile up.
        frequencies.push_back(fakeToneCall.frequency);
    }
    const std::vector<int> expected{600, 690, 780, 870, 960, 1050, 1140, 1230, 1320, 1410, 1500,
                                    1410, 1320, 1230, 1140, 1050, 960, 870, 780, 690, 600};
    assert(frequencies == expected);
}

/** @brief The LED blinks red every half second while the alarm sounds, then shows the air quality again. */
void theLedBlinksRedUntilTheMotionEnds() {
    EnvironmentMonitorHarness harness;
    calibrateInTheDark(harness);
    assert(harness.ledColor() == LedColor::Green);

    harness.setMotion(true);
    assert(harness.ledColor() == LedColor::Red);
    harness.advanceMilliseconds(500);
    assert(harness.ledColor() == LedColor::Off);
    harness.advanceMilliseconds(500);
    assert(harness.ledColor() == LedColor::Red);

    fakeNoToneCalled = false;
    harness.setMotion(false);
    assert(fakeNoToneCalled);
    assert(harness.ledColor() == LedColor::Green);
    assert(harness.logged("Intrusion alarm off: no more motion"));

    fakeToneCalled = false;
    harness.advanceMilliseconds(3000);
    assert(!fakeToneCalled); // Silent again in a NORMAL environment.
    assert(harness.ledColor() == LedColor::Green);
}

/** @brief Turning the lights on does not stop an alarm that started in the dark: it lasts until the motion ends. */
void theAlarmOutlastsTheLights() {
    EnvironmentMonitorHarness harness;
    calibrateInTheDark(harness);
    harness.setMotion(true);
    harness.takeSentReadings();

    harness.setLuminosityInLux(300);
    harness.advanceMilliseconds(1000);
    assert(harness.logged("Motion watch off: the lights are on"));
    fakeToneCalled = false;
    harness.advanceMilliseconds(100);
    assert(fakeToneCalled); // Still sounding.

    harness.setMotion(false);
    const std::vector<std::string> readings = harness.takeSentReadings();
    assert(readings.size() == 1 && parseJson(readings.front())["motion"] == false);
    assert(harness.ledColor() == LedColor::Green);

    harness.setMotion(true); // Lights on: ignored again.
    assert(harness.takeSentReadings().empty());
    assert(harness.ledColor() == LedColor::Green);
}

/** @brief The siren silences the beeps of a CRITICAL air quality, which come back when the alarm ends. */
void theSirenTakesOverTheAirQualityAlarm() {
    EnvironmentMonitorHarness harness;
    calibrateInTheDark(harness);
    harness.setAirQualityInPpm(1200);
    harness.advanceMilliseconds(1000);
    assert(harness.ledColor() == LedColor::Red);

    harness.setMotion(true);
    for (int step = 0; step < 40; step++) { // Four seconds: two CRITICAL beeps would have come.
        harness.advanceMilliseconds(100);
        assert(fakeToneCall.duration == 98); // Only siren steps, never the 500 ms CRITICAL beep.
    }

    harness.setMotion(false);
    assert(harness.ledColor() == LedColor::Red); // Back to the CRITICAL color, steady.
    fakeToneCalled = false;
    harness.advanceMilliseconds(2000);
    assert(fakeToneCalled && fakeToneCall.frequency == 2000 && fakeToneCall.duration == 500);
}

/** @brief A detection during the alarm, before the PIR settles, does not restart the siren. */
void aSecondDetectionKeepsTheSirenGoing() {
    EnvironmentMonitorHarness harness;
    calibrateInTheDark(harness);
    harness.setMotion(true);
    harness.advanceMilliseconds(300);
    assert(fakeToneCall.frequency == 870);
    harness.setMotion(true);
    harness.advanceMilliseconds(100);
    assert(fakeToneCall.frequency == 960);
}

} // namespace

int main() {
    std::printf("Running Intrusion Alarm tests...\n");
    RUN_TEST(theSirenWailsLikeAFireTruck);
    RUN_TEST(theLedBlinksRedUntilTheMotionEnds);
    RUN_TEST(theAlarmOutlastsTheLights);
    RUN_TEST(theSirenTakesOverTheAirQualityAlarm);
    RUN_TEST(aSecondDetectionKeepsTheSirenGoing);
    return 0;
}
