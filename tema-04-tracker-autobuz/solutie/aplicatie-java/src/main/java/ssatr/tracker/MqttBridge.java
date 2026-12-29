package ssatr.tracker;

import org.eclipse.paho.client.mqttv3.IMqttDeliveryToken;
import org.eclipse.paho.client.mqttv3.MqttCallback;
import org.eclipse.paho.client.mqttv3.MqttClient;
import org.eclipse.paho.client.mqttv3.MqttConnectOptions;
import org.eclipse.paho.client.mqttv3.MqttException;
import org.eclipse.paho.client.mqttv3.MqttMessage;
import org.eclipse.paho.client.mqttv3.persist.MemoryPersistence;

import java.nio.charset.StandardCharsets;
import java.time.Instant;

final class MqttBridge implements AutoCloseable {
    private static final String DEFAULT_BROKER = "tcp://control.aut.utcluj.ro:11188";

    private final String stateTopic;
    private final MqttClient client;
    private final TrackerSelection selection;

    MqttBridge(TrackerSelection selection) throws MqttException {
        this.selection = selection;
        String student = environmentOrDefault("MQTT_STUDENT", "ferent_sarah");
        String deviceId = environmentOrDefault("MQTT_DEVICE_ID", "esp32-000110");
        String broker = environmentOrDefault("MQTT_BROKER", DEFAULT_BROKER);
        if (!student.matches("[A-Za-z0-9_-]+") || !deviceId.matches("[A-Za-z0-9_-]+")) {
            throw new IllegalArgumentException(
                    "MQTT_STUDENT and MQTT_DEVICE_ID may contain only letters, digits, '_' and '-'.");
        }

        String topicRoot = "ssatr/" + student + "/devices/" + deviceId;
        this.stateTopic = topicRoot + "/tracker";
        String eventTopic = topicRoot + "/events";

        String clientId = student + "-tracker-" + System.currentTimeMillis();
        this.client = new MqttClient(broker, clientId, new MemoryPersistence());
        client.setCallback(new MqttCallback() {
            @Override
            public void connectionLost(Throwable cause) {
                System.err.println("[mqtt] connection lost: " + cause.getMessage());
            }

            @Override
            public void messageArrived(String topic, MqttMessage message) {
                String payload = new String(message.getPayload(), StandardCharsets.UTF_8).trim();
                if (topic.equals(eventTopic) && payload.startsWith("BOARDED")) {
                    System.out.printf("[mqtt] boarding confirmation received for line %s, stop %s: %s%n",
                            MqttBridge.this.selection.line(),
                            MqttBridge.this.selection.stopName(),
                            payload);
                } else {
                    System.err.printf("[mqtt] ignored unexpected event on %s: %s%n", topic, payload);
                }
            }

            @Override
            public void deliveryComplete(IMqttDeliveryToken token) {
                // This client publishes QoS 1 messages; the broker acknowledges delivery.
            }
        });

        MqttConnectOptions options = new MqttConnectOptions();
        options.setCleanSession(true);
        options.setAutomaticReconnect(true);
        client.connect(options);
        client.subscribe(eventTopic, 1);
        System.out.printf("[mqtt] connected to %s; publishing tracker state to %s and listening on %s%n",
                broker, stateTopic, eventTopic);
    }

    void publishPosition(long vehicleId, double distanceMeters) throws MqttException {
        long roundedDistance = Math.max(0, Math.round(distanceMeters));
        long blinkIntervalMs = blinkIntervalFor(roundedDistance);
        String payload = String.format(
                "%d;%d;%d;%d;%d;%d",
                selection.routeId(),
                selection.stopId(),
                vehicleId,
                roundedDistance,
                blinkIntervalMs,
                Instant.now().toEpochMilli());
        publish(payload);
    }

    void publishNoVehicle() throws MqttException {
        String payload = String.format(
                "%d;%d;-1;-1;0;%d",
                selection.routeId(),
                selection.stopId(),
                Instant.now().toEpochMilli());
        publish(payload);
    }

    private void publish(String payload) throws MqttException {
        MqttMessage message = new MqttMessage(payload.getBytes(StandardCharsets.UTF_8));
        message.setQos(1);
        message.setRetained(false);
        client.publish(stateTopic, message);
    }

    static long blinkIntervalFor(long distanceMeters) {
        long boundedDistance = Math.max(0, Math.min(distanceMeters, 1_500));
        return 250 + (boundedDistance / 50) * 100;
    }

    private static String environmentOrDefault(String name, String fallback) {
        String value = System.getenv(name);
        return value == null || value.isBlank() ? fallback : value;
    }

    @Override
    public void close() throws MqttException {
        if (client.isConnected()) {
            client.disconnect();
        }
        client.close();
    }
}
