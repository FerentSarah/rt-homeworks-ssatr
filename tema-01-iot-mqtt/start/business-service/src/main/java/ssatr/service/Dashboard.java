package ssatr.service;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;

/**
 * Ultima stare cunoscută a fiecărui device: ultima temperatură, momentul
 * ultimului mesaj, numărul de alarme etc.
 *
 * Este actualizată de thread-urile MessageProcessor și citită de CommandConsole,
 * deci accesul trebuie sincronizat.
 */
public class Dashboard {

    // TODO 5: alegeți structura de date pentru starea device-urilor
    //   (de exemplu un Map<String, ...> cu cheia deviceId)
    //   și adăugați metodele de actualizare apelate din MessageProcessor.
    private static final class DeviceState {
        private long lastMessageTimestamp;
        private long temperatureTimestamp = -1;
        private double temperature;
        private int alarmCount;
    }

    private final Map<String, DeviceState> devices = new TreeMap<>();

    public synchronized void updateTelemetry(String deviceId, long timestamp, double temperature) {
        DeviceState state = devices.computeIfAbsent(deviceId, ignored -> new DeviceState());
        updateLastMessage(state, timestamp);
        if (timestamp >= state.temperatureTimestamp) {
            state.temperature = temperature;
            state.temperatureTimestamp = timestamp;
        }
    }

    public synchronized void updateAlarm(String deviceId, long timestamp, double temperature) {
        DeviceState state = devices.computeIfAbsent(deviceId, ignored -> new DeviceState());
        updateLastMessage(state, timestamp);
        state.alarmCount++;
        if (timestamp >= state.temperatureTimestamp) {
            state.temperature = temperature;
            state.temperatureTimestamp = timestamp;
        }
    }

    public synchronized void updateStatus(String deviceId, long timestamp) {
        DeviceState state = devices.computeIfAbsent(deviceId, ignored -> new DeviceState());
        updateLastMessage(state, timestamp);
    }

    private static void updateLastMessage(DeviceState state, long timestamp) {
        state.lastMessageTimestamp = Math.max(state.lastMessageTimestamp, timestamp);
    }

    /** Afișează un tabel cu starea tuturor device-urilor. */
    public synchronized void print() {
        // TODO 5: afișați câte un rând pentru fiecare device, de exemplu:
        //   DEVICE     TEMP    ULTIMUL MESAJ   ALARME
        //   device-1   23.41   acum 1 s        2
        System.out.printf("%-18s %8s %16s %8s%n", "DEVICE", "TEMP", "ULTIMUL MESAJ", "ALARME");
        long now = System.currentTimeMillis();
        for (Map.Entry<String, DeviceState> entry : devices.entrySet()) {
            DeviceState state = entry.getValue();
            String temperature = state.temperatureTimestamp < 0 ? "--" : String.format(Locale.US, "%.2f", state.temperature);
            String messageAge = state.lastMessageTimestamp == 0 ? "--" : formatAge(Math.max(0, now - state.lastMessageTimestamp));
            System.out.printf("%-18s %8s %16s %8d%n", entry.getKey(), temperature, messageAge, state.alarmCount);
        }
        if (devices.isEmpty()) {
            System.out.println("nu exista mesaj");
        }
    }

    private static String formatAge(long ageMs) {
        if (ageMs < 1_000) {
            return "acum";
        }
        return "acum " + ageMs / 1_000 + " s";
    }
}
