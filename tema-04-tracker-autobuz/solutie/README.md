# Tema 04 – Tracker personal de autobuz

## Architecture

The user selects a real CTP line and stop in the Java console app. The Java
application gets line and stop data from the CTP REST API, then consumes live
vehicle positions from its own temporary queue bound to RabbitMQ's
`cluj.vehicles` fanout exchange. It filters vehicles to the selected `route_id`,
ignores stale positions, and calculates the closest fresh vehicle's straight-line
distance to the selected stop. Java publishes that state to MQTT. The ESP32
blinks its onboard LED faster as the bus gets closer, and sends a boarding
confirmation to Java when BOOT is pressed.

The ESP32 sketch is in `esp32_tracker`. It uses a tracker-state task, a periodic
LED task, a button task, and a GPIO interrupt routine that queues BOOT presses.

```mermaid
flowchart LR
    CTP["CTP REST API<br/>lines and stops"] --> JAVA["Java tracker"]
    CTPV["RabbitMQ<br/>cluj.vehicles fanout"] --> JAVA
    JAVA <-->|"tracker state / boarded"| MQTT["Course MQTT broker"]
    MQTT <--> ESP["ESP32-C3<br/>FreeRTOS tasks, LED, BOOT ISR"]
```

## MQTT contract

The Java app in `aplicatie-java` reads `CTP_API_KEY` from the environment,
requests `/lines`, prompts for a line label (for example `25N`), then requests
`/line?route_id=N` for that route and prompts for the stop ID. It does not print
the full line or stop lists. If a line label identifies multiple route variants,
the app shows only those matching routes so the user can choose the desired
direction. It then creates a private temporary queue bound to the
`cluj.vehicles` fanout exchange, filters updates by the selected `route_id`,
ignores positions older than 60 seconds, and reports the nearest fresh vehicle
using Haversine distance.

The ESP32 subscribes to
`ssatr/<student>/devices/<device-id>/tracker`; Java subscribes to the matching
`/events` topic. The defaults are student `ferent_sarah` and device
`esp32-000110`. The ESP32 prints its computed device ID and both topics at
startup. If its ID differs from the Java default, set `MQTT_DEVICE_ID` in the
Java process to the printed ID.

The tracker payload has six semicolon-separated fields:

`route_id;stop_id;vehicle_id;distance_m;blink_interval_ms;timestamp_ms`

`vehicle_id=-1`, `distance_m=-1`, and `blink_interval_ms=0` means no fresh
matching vehicle. Otherwise, the blink interval is 250 ms from 0-49 m, then
increases by 100 ms for each additional 50 m band through 1500 m (3250 ms from
1500 m onward). This makes neighboring distance bands more visually distinct.
The LED toggles at that interval (so a full on/off cycle takes twice the
interval); it is off when there is no fresh vehicle update. If no update arrives
for 65 seconds, the ESP32 treats the position as stale and turns the LED off.

After Java has sent the selected route and stop, BOOT works at any time; it is
not gated on the bus being nearby. A debounced press publishes
`BOARDED;route_id;stop_id;vehicle_id;timestamp_ms` on `/events` for that current
selection. It reports `vehicle_id=-1` if there is no fresh vehicle position.
Before the device receives any route/stop selection, the press is ignored and
the Serial Monitor explains that Java must be started first. Java logs boarding
confirmation messages whose payload begins with `BOARDED`.

## Run the ESP32 in Wokwi

1. Open [Wokwi ESP32](https://wokwi.com/esp32) and create a new **ESP32-C3**
   project.
2. Replace the starter `sketch.ino` contents with
   `esp32_tracker/esp32_tracker.ino`. Add a new file named `config.h` and copy
   the contents of `esp32_tracker/config.h` into it. Add `diagram.json` and copy
   `esp32_tracker/diagram.json` into it. The diagram includes a BOOT pushbutton
   on GPIO9 and an LED with a 220-ohm series resistor between GPIO8 and GND.
3. The included settings use Wokwi's `Wokwi-GUEST` network, which has no
   password. Start the simulation and open the Serial Monitor. Confirm it
   connects to Wi-Fi and note the printed device ID and MQTT topics.
4. In MQTTX, subscribe to the printed tracker topic. Start the Java application,
   enter the line label and stop ID, and confirm the six-field tracker payload appears.
   When a bus is available, the diagram's LED should blink; it should blink more
   rapidly at shorter distances. With no fresh bus position, the LED should be
   off.
5. Click the diagram's **BOOT** pushbutton once. Java should log a boarding
   confirmation. MQTTX can also inspect the `/events` payload. Stop Java with
   Ctrl+C and stop the Wokwi simulation when finished.

## Physical Wi-Fi configuration

The default sketch settings are for Wokwi. For a physical board, create
`esp32_tracker/config.local.h` with:

   ```cpp
   #define WIFI_SSID "your-2.4-GHz-network"
   #define WIFI_PASSWORD "your-network-password"
   ```

This local file is ignored by Git. Do not put Wi-Fi credentials in the tracked
`config.h`.

The API key and RabbitMQ credentials must be provided by the instructor. Do not
commit them or paste them into source files.

Set credentials in a PowerShell session before running the Java app:

```powershell
$secure = Read-Host "CTP API key" -AsSecureString
$env:CTP_API_KEY = [System.Net.NetworkCredential]::new("", $secure).Password
$env:RABBIT_HOST = "<RabbitMQ host from the instructor>"
$env:RABBIT_PORT = "<RabbitMQ port from the instructor>"
$env:RABBIT_USER = "<RabbitMQ username from the instructor>"
$rabbitSecret = Read-Host "RabbitMQ password" -AsSecureString
$env:RABBIT_PASS = [System.Net.NetworkCredential]::new("", $rabbitSecret).Password
$env:MQTT_STUDENT = "ferent_sarah"
$env:MQTT_DEVICE_ID = "esp32-000110"
mvn -f tema-04-tracker-autobuz/solutie/aplicatie-java/pom.xml compile exec:java
```

The Java program keeps running and prints the nearest matching vehicle whenever
a new position arrives, while publishing tracker state over MQTT. Stop it with
Ctrl+C.
