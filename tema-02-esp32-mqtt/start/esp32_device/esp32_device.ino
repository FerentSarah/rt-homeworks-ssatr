// Device-ul IoT din tema 01, de data aceasta pe un ESP32-C3 cu FreeRTOS.
//
// Taskul periodic publică telemetria și pune depășirile de prag în coada de
// alarme. Taskul sporadic publică alarmele cu un interval minim între ele.
// Taskul aperiodic execută comenzile primite prin MQTT.

#include "config.h"
#include "connection.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

struct AlarmEvent {
    int64_t timestamp;
    float temperature;
    float threshold;
};

struct CommandEvent {
    char text[COMMAND_MAX_LEN];
};

static QueueHandle_t alarmQueue = nullptr;
static QueueHandle_t commandQueue = nullptr;
static volatile uint32_t periodMs = PERIOD_MS_INITIAL;
static volatile float thresholdC = THRESHOLD_INITIAL;

static void periodic_task(void* parameter);
static void sporadic_task(void* parameter);
static void aperiodic_task(void* parameter);

float read_temperature(void) {
    return temperatureRead();
}

static void periodic_task(void* parameter) {
    (void)parameter;
    TickType_t lastRelease = xTaskGetTickCount();
    uint32_t previousPeriodMs = periodMs;

    for (;;) {
        const float temperature = read_temperature();
        const float threshold = thresholdC;
        const int64_t timestamp = epoch_ms();

        char telemetry[96];
        snprintf(telemetry, sizeof(telemetry), "%s;%lld;%.2f",
                 DEVICE_ID, static_cast<long long>(timestamp), temperature);
        if (!mqtt_publish("telemetry", telemetry)) {
            Serial.println("[periodic] telemetry publish failed");
        }

        if (temperature > threshold) {
            const AlarmEvent alarm = {timestamp, temperature, threshold};
            if (xQueueSend(alarmQueue, &alarm, 0) != pdTRUE) {
                Serial.println("[periodic] alarm queue full; event dropped");
            } else {
                Serial.printf("[periodic] temperature %.2f exceeds %.2f; alarm queued\n",
                              temperature, threshold);
            }
        }

        const uint32_t currentPeriodMs = periodMs;
        TickType_t periodTicks = pdMS_TO_TICKS(currentPeriodMs);
        if (periodTicks == 0) {
            periodTicks = 1;
        }
        if (currentPeriodMs != previousPeriodMs) {
            lastRelease = xTaskGetTickCount();
            previousPeriodMs = currentPeriodMs;
        }
        xTaskDelayUntil(&lastRelease, periodTicks);
    }
}

static void sporadic_task(void* parameter) {
    (void)parameter;
    AlarmEvent alarm;
    uint32_t lastPublishedAt = 0;
    bool hasPublishedAlarm = false;

    for (;;) {
        if (xQueueReceive(alarmQueue, &alarm, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        const uint32_t now = millis();
        if (hasPublishedAlarm
                && static_cast<uint32_t>(now - lastPublishedAt) < MIN_INTERARRIVAL_MS) {
            Serial.printf("[sporadic] alarm rejected: minimum interval is %lu ms\n",
                          static_cast<unsigned long>(MIN_INTERARRIVAL_MS));
            continue;
        }

        char payload[112];
        snprintf(payload, sizeof(payload), "%s;%lld;%.2f;%.2f",
                 DEVICE_ID,
                 static_cast<long long>(alarm.timestamp),
                 alarm.temperature,
                 alarm.threshold);
        if (mqtt_publish("alarm", payload)) {
            lastPublishedAt = now;
            hasPublishedAlarm = true;
            Serial.printf("[sporadic] alarm published: %s\n", payload);
        } else {
            Serial.println("[sporadic] alarm publish failed");
        }
    }
}

static bool parse_unsigned_value(const char* text, uint32_t* value) {
    if (text == nullptr || *text == '\0' || *text == '-') {
        return false;
    }

    errno = 0;
    char* end = nullptr;
    const unsigned long parsed = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0'
            || parsed == 0 || parsed > UINT32_MAX) {
        return false;
    }

    *value = static_cast<uint32_t>(parsed);
    return true;
}

static bool parse_finite_float(const char* text, float* value) {
    if (text == nullptr || *text == '\0') {
        return false;
    }

    errno = 0;
    char* end = nullptr;
    const float parsed = strtof(text, &end);
    if (errno != 0 || end == text || *end != '\0' || !isfinite(parsed)) {
        return false;
    }

    *value = parsed;
    return true;
}

static void publish_command_status(const char* result) {
    char payload[160];
    snprintf(payload, sizeof(payload), "%s;%lld;%s",
             DEVICE_ID, static_cast<long long>(epoch_ms()), result);
    if (!mqtt_publish("status", payload)) {
        Serial.printf("[command] failed to publish status: %s\n", result);
    }
}

static void process_command(const char* text) {
    char buffer[COMMAND_MAX_LEN];
    snprintf(buffer, sizeof(buffer), "%s", text);

    char* savePointer = nullptr;
    char* command = strtok_r(buffer, " \t", &savePointer);
    char* argument = strtok_r(nullptr, " \t", &savePointer);
    char* extraArgument = strtok_r(nullptr, " \t", &savePointer);

    if (command == nullptr || extraArgument != nullptr) {
        publish_command_status("ERROR invalid command format");
        return;
    }

    char result[112];
    if (strcmp(command, "SET_INTERVAL") == 0) {
        uint32_t newPeriodMs;
        if (!parse_unsigned_value(argument, &newPeriodMs)) {
            publish_command_status("ERROR SET_INTERVAL requires a positive integer in ms");
            return;
        }
        periodMs = newPeriodMs;
        snprintf(result, sizeof(result), "OK SET_INTERVAL %lu",
                 static_cast<unsigned long>(newPeriodMs));
    } else if (strcmp(command, "SET_THRESHOLD") == 0) {
        float newThreshold;
        if (!parse_finite_float(argument, &newThreshold)) {
            publish_command_status("ERROR SET_THRESHOLD requires a finite number");
            return;
        }
        thresholdC = newThreshold;
        snprintf(result, sizeof(result), "OK SET_THRESHOLD %.2f", newThreshold);
    } else if (strcmp(command, "RESET") == 0 && argument == nullptr) {
        periodMs = PERIOD_MS_INITIAL;
        thresholdC = THRESHOLD_INITIAL;
        snprintf(result, sizeof(result), "OK RESET interval=%lu threshold=%.2f",
                 static_cast<unsigned long>(PERIOD_MS_INITIAL), THRESHOLD_INITIAL);
    } else if (strcmp(command, "STATUS") == 0 && argument == nullptr) {
        snprintf(result, sizeof(result), "OK STATUS interval=%lu threshold=%.2f",
                 static_cast<unsigned long>(periodMs), thresholdC);
    } else if (strcmp(command, "RESET") == 0 || strcmp(command, "STATUS") == 0) {
        publish_command_status("ERROR command does not accept a parameter");
        return;
    } else {
        publish_command_status("ERROR unknown command");
        return;
    }

    Serial.printf("[command] %s\n", result);
    publish_command_status(result);
}

static void aperiodic_task(void* parameter) {
    (void)parameter;
    CommandEvent event;
    for (;;) {
        if (xQueueReceive(commandQueue, &event, portMAX_DELAY) == pdTRUE) {
            process_command(event.text);
        }
    }
}

void command_received(const char* text) {
    if (commandQueue == nullptr) {
        Serial.println("[mqtt] command queue is not ready");
        return;
    }

    Serial.printf("[mqtt] command received: %s\n", text);
    CommandEvent event;
    snprintf(event.text, sizeof(event.text), "%s", text);
    if (xQueueSend(commandQueue, &event, 0) != pdTRUE) {
        Serial.println("[mqtt] command queue full; command dropped");
    }
}

void setup() {
    Serial.begin(115200);
    uint32_t start = millis();
    while (!Serial && millis() - start < 3000) {
        delay(10);
    }
    delay(200);
    Serial.println();
    Serial.printf("=== tema 02: STUDENT %s, DEVICE_ID %s ===\n", STUDENT, DEVICE_ID);

    wifi_connect();
    time_sync();

    alarmQueue = xQueueCreate(10, sizeof(AlarmEvent));
    commandQueue = xQueueCreate(8, sizeof(CommandEvent));
    if (alarmQueue == nullptr || commandQueue == nullptr) {
        Serial.println("Failed to create FreeRTOS queues.");
        while (true) {
            delay(1000);
        }
    }

    mqtt_start();

    const BaseType_t periodicCreated =
            xTaskCreate(periodic_task, "periodic", 4096, nullptr, 3, nullptr);
    const BaseType_t sporadicCreated =
            xTaskCreate(sporadic_task, "sporadic", 4096, nullptr, 3, nullptr);
    const BaseType_t aperiodicCreated =
            xTaskCreate(aperiodic_task, "aperiodic", 4096, nullptr, 2, nullptr);
    if (periodicCreated != pdPASS || sporadicCreated != pdPASS
            || aperiodicCreated != pdPASS) {
        Serial.println("Failed to create a FreeRTOS task.");
        while (true) {
            delay(1000);
        }
    }
}

void loop() {
    delay(1000);
}
