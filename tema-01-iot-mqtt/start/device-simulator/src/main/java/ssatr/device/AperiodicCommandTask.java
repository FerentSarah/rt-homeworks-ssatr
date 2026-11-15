package ssatr.device;

import java.util.concurrent.BlockingQueue;
import java.util.Locale;

/**
 * TASK APERIODIC: execută comenzile primite de la business service.
 *
 * Comenzile sosesc oricând, pe MQTT, fără un interval minim între ele, și sunt
 * puse în coada commands. Fiecare comandă eliberează un job al taskului.
 * Comenzi care trebuie suportate:
 *
 *   SET_INTERVAL <ms>       schimbă perioada T a taskului periodic
 *   SET_THRESHOLD <valoare> schimbă pragul de alarmă
 *   RESET                   readuce senzorul la valoarea inițială
 *   STATUS                  raportează perioada și pragul curente
 *
 * După executarea fiecărei comenzi, device-ul publică pe Config.statusTopic(deviceId)
 * o confirmare: "deviceId;timestamp;text", de exemplu
 * "device-1;1727600000000;OK SET_INTERVAL 1000".
 */
public class AperiodicCommandTask implements Runnable {

    private final String deviceId;
    private final TemperatureSensor sensor;
    private final MqttConnection mqtt;
    private final BlockingQueue<String> commands;
    private final PeriodicTelemetryTask periodic;

    public AperiodicCommandTask(String deviceId, TemperatureSensor sensor, MqttConnection mqtt,
                                BlockingQueue<String> commands, PeriodicTelemetryTask periodic) {
        this.deviceId = deviceId;
        this.sensor = sensor;
        this.mqtt = mqtt;
        this.commands = commands;
        this.periodic = periodic;
    }

    @Override
    public void run() {
        // TODO 3: implementați taskul aperiodic:
        //   - preluați comenzile din coadă: commands.take()
        //   - separați numele comenzii de parametru: command.split(" ")
        //   - executați comanda (periodic.setPeriodMs(...), sensor.reset() etc.)
        //   - publicați confirmarea pe Config.statusTopic(deviceId)
        //   - o comandă necunoscută sau un parametru invalid nu trebuie să
        //     oprească taskul: publicați "ERROR <motiv>"
        //
        // Vezi exemplul exemple/01-taskuri/.../AperiodicTaskExample.java
        try {
            while (!Thread.currentThread().isInterrupted()) {
                String command = commands.take();
                String response;
                try {
                    response = execute(command);
                } catch (IllegalArgumentException e) {
                    response = "ERROR " + e.getMessage();
                }
                publishStatus(response);
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    private String execute(String command) {
        String[] parts = command == null ? new String[0] : command.trim().split("\\s+");
        if (parts.length == 0 || parts[0].isEmpty()) {
            throw new IllegalArgumentException("empty");
        }

        return switch (parts[0]) {
            case "SET_INTERVAL" -> {
                requireArgumentCount(parts, 2);
                long periodMs;
                try {
                    periodMs = Long.parseLong(parts[1]);
                } catch (NumberFormatException e) {
                    throw new IllegalArgumentException("perioada trb sa fie pozitiva");
                }
                if (periodMs <= 0 || periodMs > Long.MAX_VALUE / 1_000_000L) {
                    throw new IllegalArgumentException("perioada trb sa fie pozitiva");
                }
                periodic.setPeriodMs(periodMs);
                yield "OK SET_INTERVAL " + periodMs;
            }
            case "SET_THRESHOLD" -> {
                requireArgumentCount(parts, 2);
                double threshold;
                try {
                    threshold = Double.parseDouble(parts[1]);
                } catch (NumberFormatException e) {
                    throw new IllegalArgumentException("trb sa fie un nr");
                }
                if (!Double.isFinite(threshold)) {
                    throw new IllegalArgumentException("trb sa fie un nr finit");
                }
                periodic.setThreshold(threshold);
                yield String.format(Locale.US, "OK SET_THRESHOLD %.2f", threshold);
            }
            case "RESET" -> {
                requireArgumentCount(parts, 1);
                sensor.reset();
                yield "OK RESET";
            }
            case "STATUS" -> {
                requireArgumentCount(parts, 1);
                yield String.format(Locale.US, "OK STATUS periodMs=%d threshold=%.2f",
                        periodic.getPeriodMs(), periodic.getThreshold());
            }
            default -> throw new IllegalArgumentException("error " + parts[0]);
        };
    }

    private static void requireArgumentCount(String[] parts, int expected) {
        if (parts.length != expected) {
            throw new IllegalArgumentException("error " + parts[0]);
        }
    }

    private void publishStatus(String response) {
        long timestamp = System.currentTimeMillis();
        String safeResponse = response.replace(';', ' ');
        String message = String.format(Locale.US, "%s;%d;%s", deviceId, timestamp, safeResponse);
        mqtt.publish(Config.statusTopic(deviceId), message);
        System.out.println("RASPUNS " + message);
    }
}
