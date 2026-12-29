#if __has_include("config.local.h")
#include "config.local.h"
#endif

#include "config.h"

#include <WiFi.h>
#include <esp_mac.h>
#include <mqtt_client.h>
#include <sys/time.h>
#include <time.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <stdlib.h>
#include <string.h>

struct TrackerUpdate {
    int64_t routeId;
    int64_t stopId;
    int64_t vehicleId;
    int64_t distanceMeters;
    int64_t blinkIntervalMs;
    int64_t timestampMs;
};

struct TrackerState {
    TrackerUpdate update;
    uint32_t receivedAtMs;
    bool hasUpdate;
};

struct ButtonPress {
    TickType_t tick;
};

static char deviceId[16];
static char trackerTopic[128];
static char eventTopic[128];
static esp_mqtt_client_handle_t mqttClient = nullptr;
static QueueHandle_t trackerQueue = nullptr;
static QueueHandle_t buttonQueue = nullptr;
static SemaphoreHandle_t trackerMutex = nullptr;
static TrackerState trackerState = {};

static void tracker_task(void* parameter);
static void led_task(void* parameter);
static void button_task(void* parameter);
static void IRAM_ATTR button_isr();
static void mqtt_event_handler(void* argument, esp_event_base_t base,
                               int32_t eventId, void* eventData);

static void make_device_id() {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(deviceId, sizeof(deviceId), "esp32-%02x%02x%02x",
             mac[3], mac[4], mac[5]);
}

static void make_topics() {
    snprintf(trackerTopic, sizeof(trackerTopic),
             "ssatr/%s/devices/%s/tracker", STUDENT, deviceId);
    snprintf(eventTopic, sizeof(eventTopic),
             "ssatr/%s/devices/%s/events", STUDENT, deviceId);
}

static int64_t epoch_ms() {
    struct timeval now;
    gettimeofday(&now, nullptr);
    return static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_usec / 1000;
}

static bool read_field(const char*& cursor, char delimiter, int64_t& value) {
    char* end = nullptr;
    long long parsed = strtoll(cursor, &end, 10);
    if (end == cursor) {
        return false;
    }
    if (delimiter == '\0' ? *end != '\0' : *end != delimiter) {
        return false;
    }
    value = static_cast<int64_t>(parsed);
    cursor = delimiter == '\0' ? end : end + 1;
    return true;
}

static bool parse_tracker_payload(char* payload, TrackerUpdate& update) {
    size_t length = strlen(payload);
    while (length > 0 && (payload[length - 1] == '\r' || payload[length - 1] == '\n')) {
        payload[--length] = '\0';
    }

    const char* cursor = payload;
    if (!read_field(cursor, ';', update.routeId)
            || !read_field(cursor, ';', update.stopId)
            || !read_field(cursor, ';', update.vehicleId)
            || !read_field(cursor, ';', update.distanceMeters)
            || !read_field(cursor, ';', update.blinkIntervalMs)
            || !read_field(cursor, '\0', update.timestampMs)) {
        return false;
    }
    if (update.routeId <= 0 || update.stopId <= 0 || update.timestampMs <= 0) {
        return false;
    }
    if (update.vehicleId == -1) {
        return update.distanceMeters == -1 && update.blinkIntervalMs == 0;
    }
    return update.vehicleId >= 0
            && update.distanceMeters >= 0
            && update.blinkIntervalMs >= 1
            && update.blinkIntervalMs <= 10000;
}

static void connect_wifi() {
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    Serial.printf("Connecting to Wi-Fi %s", WIFI_SSID);
    while (WiFi.status() != WL_CONNECTED) {
        delay(500);
        Serial.print(".");
    }
    Serial.printf("\nWi-Fi connected: %s\n", WiFi.localIP().toString().c_str());
}

static void synchronize_time() {
    configTime(0, 0, NTP_SERVER);
    struct tm now;
    if (getLocalTime(&now, 10000)) {
        Serial.println("Clock synchronized with SNTP.");
    } else {
        Serial.println("SNTP unavailable; boarding timestamp may be inaccurate.");
    }
}

static void start_mqtt() {
    static char clientId[64];
    snprintf(clientId, sizeof(clientId), "%s-%s", STUDENT, deviceId);

    esp_mqtt_client_config_t config = {};
    config.broker.address.uri = BROKER_URI;
    config.credentials.client_id = clientId;
    mqttClient = esp_mqtt_client_init(&config);
    if (mqttClient == nullptr) {
        Serial.println("Failed to initialize MQTT client.");
        return;
    }
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(
            mqttClient, MQTT_EVENT_ANY, mqtt_event_handler, nullptr));
    ESP_ERROR_CHECK(esp_mqtt_client_start(mqttClient));
}

static void mqtt_event_handler(void* argument, esp_event_base_t base,
                               int32_t eventId, void* eventData) {
    (void)argument;
    (void)base;
    auto* event = static_cast<esp_mqtt_event_handle_t>(eventData);

    if (eventId == MQTT_EVENT_CONNECTED) {
        int messageId = esp_mqtt_client_subscribe(mqttClient, trackerTopic, 1);
        Serial.printf("[mqtt] connected; subscribed to %s (id=%d)\n",
                      trackerTopic, messageId);
    } else if (eventId == MQTT_EVENT_DISCONNECTED) {
        Serial.println("[mqtt] disconnected; client will reconnect");
    } else if (eventId == MQTT_EVENT_DATA) {
        if (event->topic_len != static_cast<int>(strlen(trackerTopic))
                || memcmp(event->topic, trackerTopic, event->topic_len) != 0) {
            return;
        }
        if (event->current_data_offset != 0
                || event->data_len != event->total_data_len
                || event->data_len >= 128) {
            Serial.println("[mqtt] tracker message was too large or fragmented");
            return;
        }

        char payload[128];
        memcpy(payload, event->data, event->data_len);
        payload[event->data_len] = '\0';
        TrackerUpdate update;
        if (!parse_tracker_payload(payload, update)) {
            Serial.printf("[mqtt] invalid tracker payload: %s\n", payload);
            return;
        }
        if (xQueueOverwrite(trackerQueue, &update) != pdPASS) {
            Serial.println("[mqtt] failed to queue tracker update");
        }
    } else if (eventId == MQTT_EVENT_ERROR) {
        Serial.println("[mqtt] error communicating with broker");
    }
}

static void tracker_task(void* parameter) {
    (void)parameter;
    TrackerUpdate update;
    for (;;) {
        if (xQueueReceive(trackerQueue, &update, portMAX_DELAY) != pdPASS) {
            continue;
        }
        if (xSemaphoreTake(trackerMutex, portMAX_DELAY) != pdTRUE) {
            Serial.println("[tracker] failed to lock state");
            continue;
        }
        trackerState.update = update;
        trackerState.receivedAtMs = millis();
        trackerState.hasUpdate = true;
        xSemaphoreGive(trackerMutex);

        if (update.vehicleId < 0) {
            Serial.printf("[tracker] no fresh bus for route %lld, stop %lld\n",
                          static_cast<long long>(update.routeId),
                          static_cast<long long>(update.stopId));
        } else {
            Serial.printf("[tracker] vehicle %lld is %lld m away; LED interval %lld ms\n",
                          static_cast<long long>(update.vehicleId),
                          static_cast<long long>(update.distanceMeters),
                          static_cast<long long>(update.blinkIntervalMs));
        }
    }
}

static void led_task(void* parameter) {
    (void)parameter;
    bool nextOn = true;
    for (;;) {
        TrackerState snapshot;
        if (xSemaphoreTake(trackerMutex, portMAX_DELAY) != pdTRUE) {
            Serial.println("[led] failed to read tracker state");
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        snapshot = trackerState;
        xSemaphoreGive(trackerMutex);

        const bool positionIsFresh = snapshot.hasUpdate
                && millis() - snapshot.receivedAtMs <= TRACKER_TIMEOUT_MS;
        const bool busIsAvailable = positionIsFresh
                && snapshot.update.vehicleId >= 0
                && snapshot.update.blinkIntervalMs > 0;
        if (!busIsAvailable) {
            digitalWrite(LED_PIN, LOW);
            nextOn = true;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        digitalWrite(LED_PIN, nextOn ? HIGH : LOW);
        nextOn = !nextOn;
        vTaskDelay(pdMS_TO_TICKS(snapshot.update.blinkIntervalMs));
    }
}

static void IRAM_ATTR button_isr() {
    const ButtonPress press = {xTaskGetTickCountFromISR()};
    BaseType_t higherPriorityTaskWoken = pdFALSE;
    if (xQueueSendFromISR(buttonQueue, &press, &higherPriorityTaskWoken) != pdTRUE) {
        portYIELD_FROM_ISR(higherPriorityTaskWoken);
        return;
    }
    portYIELD_FROM_ISR(higherPriorityTaskWoken);
}

static void button_task(void* parameter) {
    (void)parameter;
    TickType_t lastAcceptedPress = 0;
    ButtonPress press;

    for (;;) {
        if (xQueueReceive(buttonQueue, &press, portMAX_DELAY) != pdPASS) {
            continue;
        }
        if (lastAcceptedPress != 0
                && press.tick - lastAcceptedPress < pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS)) {
            continue;
        }
        lastAcceptedPress = press.tick;

        TrackerState snapshot;
        if (xSemaphoreTake(trackerMutex, portMAX_DELAY) != pdTRUE) {
            Serial.println("[button] failed to read tracker state");
            continue;
        }
        snapshot = trackerState;
        xSemaphoreGive(trackerMutex);

        if (!snapshot.hasUpdate
                || snapshot.update.routeId <= 0
                || snapshot.update.stopId <= 0) {
            Serial.println("[button] no selected route/stop received yet; start Java tracker first");
            continue;
        }

        int64_t routeId = snapshot.update.routeId;
        int64_t stopId = snapshot.update.stopId;
        bool positionIsFresh = snapshot.hasUpdate
                && millis() - snapshot.receivedAtMs <= TRACKER_TIMEOUT_MS;
        int64_t vehicleId = positionIsFresh && snapshot.update.vehicleId >= 0
                ? snapshot.update.vehicleId
                : -1;

        char payload[96];
        snprintf(payload, sizeof(payload), "BOARDED;%lld;%lld;%lld;%lld",
                 static_cast<long long>(routeId),
                 static_cast<long long>(stopId),
                 static_cast<long long>(vehicleId),
                 static_cast<long long>(epoch_ms()));
        int messageId = mqttClient == nullptr ? -1
                : esp_mqtt_client_publish(mqttClient, eventTopic, payload, 0, 1, 0);
        if (messageId < 0) {
            Serial.println("[button] failed to publish boarding confirmation");
        } else {
            Serial.printf("[button] published %s\n", payload);
        }
    }
}

void setup() {
    Serial.begin(115200);
    delay(200);

    make_device_id();
    make_topics();
    Serial.printf("=== Tema 04 tracker: %s, device %s ===\n", STUDENT, deviceId);
    Serial.printf("Tracker topic: %s\nEvents topic: %s\n", trackerTopic, eventTopic);

    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);
    pinMode(BUTTON_PIN, INPUT_PULLUP);

    trackerQueue = xQueueCreate(1, sizeof(TrackerUpdate));
    buttonQueue = xQueueCreate(8, sizeof(ButtonPress));
    trackerMutex = xSemaphoreCreateMutex();
    if (trackerQueue == nullptr || buttonQueue == nullptr || trackerMutex == nullptr) {
        Serial.println("Failed to create FreeRTOS queue or mutex.");
        while (true) {
            delay(1000);
        }
    }

    connect_wifi();
    synchronize_time();

    if (xTaskCreate(tracker_task, "tracker", 4096, nullptr, 3, nullptr) != pdPASS
            || xTaskCreate(led_task, "led", 4096, nullptr, 2, nullptr) != pdPASS
            || xTaskCreate(button_task, "button", 4096, nullptr, 3, nullptr) != pdPASS) {
        Serial.println("Failed to create a FreeRTOS task.");
        while (true) {
            delay(1000);
        }
    }

    attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), button_isr, FALLING);
    start_mqtt();
}

void loop() {
    delay(1000);
}
