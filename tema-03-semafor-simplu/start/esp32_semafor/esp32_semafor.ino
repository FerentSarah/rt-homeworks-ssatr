// Semafor pentru pietoni, cu buton, pe ESP32-C3 Super Mini.
//
// Placa este controlerul semaforului; lămpile sunt desenate de dashboard, care
// le aprinde după mesajele "lights" publicate de placă. Patru activități:
//
//   ISR buton BOOT ----+
//                      +--(coada butonului)--> task sporadic
//   command_received --+   (BUTTON)                 |
//                                                   v
//                                         [ starea semaforului ] <-- mutex
//                                            ^          |
//                                            |          v
//                         task periodic de control   task periodic de ieșire
//                         (fazele, T = 100 ms)       (lămpile, T = 500 ms) --> lights
//
// Gata implementate (nu trebuie modificate):
//   config.h         setările: Wi-Fi, broker, STUDENT, pinii, perioadele, duratele fazelor
//   connection.h/cpp Wi-Fi, ora exactă (SNTP), clientul MQTT, mqtt_publish(), epoch_ms()
//
// Implementarea semaforului este în acest fișier; comunicația este în
// connection.h/cpp.
//
// Placa: ESP32C3 Dev Module, USB CDC On Boot: Enabled. Serial Monitor: 115200 baud.

#include "config.h"
#include "connection.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

// Fazele semaforului (vezi tabelul și diagrama din README.md). Numele din
// PHASE_NAMES sunt cele din mesajul "lights", în aceeași ordine ca în enum.
enum Phase { CAR_GREEN, CAR_YELLOW, ALL_RED, PED_GREEN };
const char* const PHASE_NAMES[] = {"CAR_GREEN", "CAR_YELLOW", "ALL_RED", "PED_GREEN"};

// Culorile unei lămpi, cu numele din mesajul "lights".
enum Light { RED, YELLOW, GREEN };
const char* const LIGHT_NAMES[] = {"RED", "YELLOW", "GREEN"};

struct SemaphoreState {
    Phase phase;
    uint32_t phaseStartedMs;
    bool pedestrianWaiting;
};

struct ButtonPress {
    TickType_t arrivalTick;
};

static SemaphoreState semaphoreState;
static SemaphoreHandle_t stateMutex = nullptr;
static QueueHandle_t buttonQueue = nullptr;
static volatile bool isrQueueOverflow = false;

static void control_task(void* parameter);
static void output_task(void* parameter);
static void button_task(void* parameter);
void IRAM_ATTR button_isr(void);

// Apelată de clientul MQTT pentru fiecare comandă primită (vezi connection.h).
void command_received(const char* text) {
    if (strcmp(text, "BUTTON") != 0) {
        Serial.printf("[mqtt] comandă ignorată: %s\n", text);
        return;
    }

    const ButtonPress press = {xTaskGetTickCount()};
    if (xQueueSend(buttonQueue, &press, 0) != pdTRUE) {
        Serial.println("[mqtt] coada butonului este plină; apăsarea a fost pierdută");
    } else {
        Serial.println("[mqtt] apăsare BUTTON pusă în coadă");
    }
}

void IRAM_ATTR button_isr(void) {
    const ButtonPress press = {xTaskGetTickCountFromISR()};
    BaseType_t higherPriorityTaskWoken = pdFALSE;
    if (xQueueSendFromISR(buttonQueue, &press, &higherPriorityTaskWoken) != pdTRUE) {
        isrQueueOverflow = true;
    }
    portYIELD_FROM_ISR(higherPriorityTaskWoken);
}

static void control_task(void* parameter) {
    (void)parameter;
    TickType_t lastWake = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(CONTROL_PERIOD_MS);

    for (;;) {
        const uint32_t now = millis();
        Phase changedTo = CAR_GREEN;
        bool phaseChanged = false;

        if (xSemaphoreTake(stateMutex, portMAX_DELAY) == pdTRUE) {
            const uint32_t elapsed = now - semaphoreState.phaseStartedMs;

            switch (semaphoreState.phase) {
                case CAR_GREEN:
                    if (semaphoreState.pedestrianWaiting && elapsed >= CAR_GREEN_MIN_MS) {
                        semaphoreState.phase = CAR_YELLOW;
                        phaseChanged = true;
                    }
                    break;
                case CAR_YELLOW:
                    if (elapsed >= CAR_YELLOW_MS) {
                        semaphoreState.phase = ALL_RED;
                        phaseChanged = true;
                    }
                    break;
                case ALL_RED:
                    if (elapsed >= ALL_RED_MS) {
                        semaphoreState.phase = PED_GREEN;
                        semaphoreState.pedestrianWaiting = false;
                        phaseChanged = true;
                    }
                    break;
                case PED_GREEN:
                    if (elapsed >= PED_GREEN_MS) {
                        semaphoreState.phase = CAR_GREEN;
                        phaseChanged = true;
                    }
                    break;
            }

            if (phaseChanged) {
                semaphoreState.phaseStartedMs = now;
                changedTo = semaphoreState.phase;
            }
            xSemaphoreGive(stateMutex);
        } else {
            Serial.println("[control] nu am putut lua mutexul stării");
        }

        if (phaseChanged) {
            Serial.printf("[control] fază nouă: %s\n", PHASE_NAMES[changedTo]);
        }
        xTaskDelayUntil(&lastWake, period);
    }
}

static void output_task(void* parameter) {
    (void)parameter;
    TickType_t lastWake = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(OUTPUT_PERIOD_MS);

    for (;;) {
        SemaphoreState snapshot;
        if (xSemaphoreTake(stateMutex, portMAX_DELAY) != pdTRUE) {
            Serial.println("[output] nu am putut lua mutexul stării");
            xTaskDelayUntil(&lastWake, period);
            continue;
        }
        snapshot = semaphoreState;
        xSemaphoreGive(stateMutex);

        Light carLight = RED;
        Light pedestrianLight = RED;
        switch (snapshot.phase) {
            case CAR_GREEN:
                carLight = GREEN;
                break;
            case CAR_YELLOW:
                carLight = YELLOW;
                break;
            case ALL_RED:
                break;
            case PED_GREEN:
                pedestrianLight = GREEN;
                break;
        }

        uint32_t secondsRemaining = 0;
        if (snapshot.phase == PED_GREEN) {
            const uint32_t elapsed = millis() - snapshot.phaseStartedMs;
            const uint32_t remainingMs =
                elapsed >= PED_GREEN_MS ? 0 : PED_GREEN_MS - elapsed;
            secondsRemaining = (remainingMs + 999) / 1000;
        }

        digitalWrite(LED_PIN, snapshot.pedestrianWaiting ? LOW : HIGH);

        char message[128];
        snprintf(message, sizeof(message), "%s;%lld;%s;%s;%s;%d;%lu", DEVICE_ID,
                 (long long)epoch_ms(), PHASE_NAMES[snapshot.phase], LIGHT_NAMES[carLight],
                 LIGHT_NAMES[pedestrianLight], snapshot.pedestrianWaiting ? 1 : 0,
                 (unsigned long)secondsRemaining);
        mqtt_publish("lights", message);

        xTaskDelayUntil(&lastWake, period);
    }
}

static void button_task(void* parameter) {
    (void)parameter;
    ButtonPress press;
    TickType_t lastAcceptedTick = 0;
    bool hasAcceptedPress = false;
    const TickType_t minimumInterval = pdMS_TO_TICKS(MIN_INTERARRIVAL_MS);

    for (;;) {
        if (xQueueReceive(buttonQueue, &press, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (isrQueueOverflow) {
            isrQueueOverflow = false;
            Serial.println("[button] coada s-a umplut; una sau mai multe apăsări BOOT s-au pierdut");
        }

        const TickType_t elapsedTicks = press.arrivalTick - lastAcceptedTick;
        if (hasAcceptedPress && elapsedTicks < minimumInterval) {
            Serial.printf("[button] apăsare respinsă: interval %lu ms (minim %lu ms)\n",
                          (unsigned long)pdTICKS_TO_MS(elapsedTicks),
                          (unsigned long)MIN_INTERARRIVAL_MS);
            continue;
        }

        lastAcceptedTick = press.arrivalTick;
        hasAcceptedPress = true;
        if (xSemaphoreTake(stateMutex, portMAX_DELAY) == pdTRUE) {
            semaphoreState.pedestrianWaiting = true;
            xSemaphoreGive(stateMutex);
            Serial.println("[button] cerere pieton acceptată");
        } else {
            Serial.println("[button] nu am putut lua mutexul stării");
        }
    }
}

void setup() {
    Serial.begin(115200);
    // Fără așteptare la scriere: cu placa la USB, dar fără Serial Monitor deschis,
    // fiecare Serial.printf() ar aștepta până la 2 s să fie citit și ar întârzia
    // taskul care scrie. Așa, textul pe care nu-l citește nimeni se pierde.
    Serial.setTxTimeoutMs(0);
    uint32_t t = millis();
    while (!Serial && millis() - t < 3000) delay(10);  // așteptăm Serial Monitor, cel mult 3 s
    delay(200);
    Serial.println();
    Serial.printf("=== tema 03: STUDENT %s, DEVICE_ID %s ===\n", STUDENT, DEVICE_ID);

    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, HIGH);  // LED stins
    pinMode(BUTTON_PIN, INPUT_PULLUP);

    wifi_connect();
    time_sync();

    stateMutex = xSemaphoreCreateMutex();
    buttonQueue = xQueueCreate(10, sizeof(ButtonPress));
    if (stateMutex == nullptr || buttonQueue == nullptr) {
        Serial.println("[setup] eroare: nu s-a putut crea mutexul sau coada butonului");
        return;
    }
    semaphoreState.phase = CAR_GREEN;
    semaphoreState.phaseStartedMs = millis();
    semaphoreState.pedestrianWaiting = false;

    mqtt_start();

    const BaseType_t controlCreated =
        xTaskCreate(control_task, "semafor_control", 4096, nullptr, 4, nullptr);
    const BaseType_t outputCreated =
        xTaskCreate(output_task, "semafor_output", 4096, nullptr, 3, nullptr);
    const BaseType_t buttonCreated =
        xTaskCreate(button_task, "semafor_button", 4096, nullptr, 2, nullptr);
    if (controlCreated != pdPASS || outputCreated != pdPASS || buttonCreated != pdPASS) {
        Serial.println("[setup] eroare: nu s-au putut crea toate taskurile");
        return;
    }

    attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), button_isr, FALLING);
}

void loop() {
    // Totul se face în taskuri: loop() nu are nimic de făcut.
    delay(1000);
}
