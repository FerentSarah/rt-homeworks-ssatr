package ssatr.service;

import java.util.concurrent.BlockingQueue;

/**
 * Preia mesajele de un anumit tip ("telemetry", "alarm" sau "status") din coada
 * inbox, le salvează și actualizează dashboard-ul.
 *
 * Formatul mesajelor (câmpuri separate prin ";"):
 *   telemetry:  deviceId;timestamp;temperatura
 *   alarm:      deviceId;timestamp;temperatura;prag
 *   status:     deviceId;timestamp;text
 */
public class MessageProcessor implements Runnable {

    private final String kind;
    private final BlockingQueue<String> inbox;
    private final CsvStorage storage;
    private final Dashboard dashboard;

    public MessageProcessor(String kind, BlockingQueue<String> inbox, CsvStorage storage, Dashboard dashboard) {
        this.kind = kind;
        this.inbox = inbox;
        this.storage = storage;
        this.dashboard = dashboard;
    }

    @Override
    public void run() {
        try {
            while (!Thread.currentThread().isInterrupted()) {
                String message = inbox.take();
                storage.append(kind, message);
                try {
                    process(message);
                } catch (IllegalArgumentException exception) {
                    System.err.printf("Mesaj %s invalid, ignorat: %s (%s)%n",
                            kind, message, exception.getMessage());
                }
            }
        } catch (InterruptedException exception) {
            Thread.currentThread().interrupt();
        }
    }

    private void process(String message) {
        if (message == null) {
            throw new IllegalArgumentException("mesaj null");
        }
        String[] fields = switch (kind) {
            case "telemetry", "alarm" -> message.split(";", -1);
            case "status" -> message.split(";", 3);
            default -> throw new IllegalArgumentException("tip de mesaj necunoscut " + kind);
        };
        int expectedFields = switch (kind) {
            case "telemetry" -> 3;
            case "alarm" -> 4;
            case "status" -> 3;
            default -> throw new IllegalArgumentException("tip de mesaj necunoscut " + kind);
        };
        if (fields.length != expectedFields || fields[0].isBlank()) {
            throw new IllegalArgumentException("format de mesaj invalid");
        }

        long timestamp = parseTimestamp(fields[1]);
        switch (kind) {
            case "telemetry" -> dashboard.updateTelemetry(
                    fields[0], timestamp, parseFiniteDouble(fields[2], "temperatura"));
            case "alarm" -> {
                double temperature = parseFiniteDouble(fields[2], "temperatura");
                parseFiniteDouble(fields[3], "prag");
                dashboard.updateAlarm(fields[0], timestamp, temperature);
                System.out.println("[ALARM] " + message);
            }
            case "status" -> {
                if (fields[2].isBlank()) {
                    throw new IllegalArgumentException("text status gol");
                }
                dashboard.updateStatus(fields[0], timestamp);
                System.out.println("[STATUS] " + message);
            }
            default -> throw new IllegalArgumentException("tip de mesaj necunoscut " + kind);
        }
    }

    private static long parseTimestamp(String value) {
        try {
            long timestamp = Long.parseLong(value);
            if (timestamp < 0) {
                throw new IllegalArgumentException("timestamp negativ");
            }
            return timestamp;
        } catch (NumberFormatException exception) {
            throw new IllegalArgumentException("timestamp invalid", exception);
        }
    }

    private static double parseFiniteDouble(String value, String fieldName) {
        try {
            double number = Double.parseDouble(value);
            if (!Double.isFinite(number)) {
                throw new IllegalArgumentException(fieldName + " nefinit");
            }
            return number;
        } catch (NumberFormatException exception) {
            throw new IllegalArgumentException(fieldName + " invalid", exception);
        }
    }
}
