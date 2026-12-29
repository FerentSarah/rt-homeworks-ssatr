package ssatr.tracker;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.rabbitmq.client.Channel;
import com.rabbitmq.client.Connection;
import com.rabbitmq.client.ConnectionFactory;
import com.rabbitmq.client.DeliverCallback;
import org.eclipse.paho.client.mqttv3.MqttException;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.time.Duration;
import java.time.Instant;
import java.util.Comparator;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

final class VehicleTracker implements AutoCloseable {
    private static final String EXCHANGE = "cluj.vehicles";
    private static final long MAX_POSITION_AGE_SECONDS = 60;
    private static final ObjectMapper JSON = new ObjectMapper();

    private final TrackerSelection selection;
    private final MqttBridge mqtt;
    private final Map<Long, VehiclePosition> latestByVehicle = new ConcurrentHashMap<>();
    private final Connection connection;
    private final Channel channel;
    private final String queueName;
    private final ScheduledExecutorService freshnessTask =
            Executors.newSingleThreadScheduledExecutor(runnable -> {
                Thread thread = new Thread(runnable, "vehicle-freshness-check");
                thread.setDaemon(true);
                return thread;
            });

    VehicleTracker(TrackerSelection selection, MqttBridge mqtt) throws IOException, TimeoutException {
        this.selection = selection;
        this.mqtt = mqtt;

        ConnectionFactory factory = new ConnectionFactory();
        factory.setHost(requiredEnvironment("RABBIT_HOST"));
        factory.setPort(Integer.parseInt(requiredEnvironment("RABBIT_PORT")));
        factory.setUsername(requiredEnvironment("RABBIT_USER"));
        factory.setPassword(requiredEnvironment("RABBIT_PASS"));
        factory.setAutomaticRecoveryEnabled(true);

        this.connection = factory.newConnection("bus-tracker-" + selection.routeId());
        this.channel = connection.createChannel();
        channel.exchangeDeclare(EXCHANGE, "fanout", false);
        this.queueName = channel.queueDeclare().getQueue();
        channel.queueBind(queueName, EXCHANGE, "");
    }

    void start() throws IOException, MqttException {
        System.out.printf("Listening to RabbitMQ exchange %s for route_id=%d, stop=%s.%n",
                EXCHANGE, selection.routeId(), selection.stopName());
        System.out.println("Waiting for fresh vehicle positions (Ctrl+C to stop)...");
        mqtt.publishNoVehicle();

        DeliverCallback callback = (consumerTag, delivery) -> {
            String json = new String(delivery.getBody(), StandardCharsets.UTF_8);
            try {
                handleVehicle(JSON.readTree(json));
            } catch (IOException | IllegalArgumentException exception) {
                System.err.println("Ignoring invalid vehicle message: " + exception.getMessage());
            }
        };
        channel.basicConsume(queueName, true, callback, consumerTag -> { });
        freshnessTask.scheduleAtFixedRate(() -> {
            try {
                removeExpiredPositions(Instant.now());
                reportNearestVehicle();
            } catch (RuntimeException exception) {
                System.err.println("Vehicle freshness check failed: " + exception.getMessage());
            }
        }, 10, 10, TimeUnit.SECONDS);
    }

    private void handleVehicle(JsonNode message) {
        long routeId = requiredLong(message, "route_id");
        long id = requiredLong(message, "id");
        if (routeId != selection.routeId()) {
            return;
        }

        double latitude = requiredDouble(message, "lat");
        double longitude = requiredDouble(message, "lon");
        long ageSeconds = requiredLong(message, "age");
        if (ageSeconds < 0 || ageSeconds > MAX_POSITION_AGE_SECONDS) {
            latestByVehicle.remove(id);
            System.out.printf("Ignoring stale position for vehicle %d (age=%d s).%n",
                    id, ageSeconds);
            return;
        }

        String label = message.path("label").asText(Long.toString(id));
        double speed = message.path("speed").isNumber()
                ? message.path("speed").asDouble()
                : 0.0;
        VehiclePosition position = new VehiclePosition(
                id, label, routeId, latitude, longitude, speed, ageSeconds, Instant.now());
        latestByVehicle.put(id, position);
        removeExpiredPositions(position.receivedAt());
        reportNearestVehicle();
    }

    private void removeExpiredPositions(Instant now) {
        latestByVehicle.values().removeIf(position -> {
            long elapsedSeconds = Duration.between(position.receivedAt(), now).toSeconds();
            return position.ageSeconds() + elapsedSeconds > MAX_POSITION_AGE_SECONDS;
        });
    }

    private void reportNearestVehicle() {
        var nearest = latestByVehicle.values().stream()
                .min(Comparator.comparingDouble(position -> distanceMeters(
                        selection.stopLatitude(), selection.stopLongitude(),
                        position.latitude(), position.longitude())));
        if (nearest.isEmpty()) {
            try {
                mqtt.publishNoVehicle();
            } catch (MqttException exception) {
                System.err.println("[mqtt] failed to publish no-vehicle state: "
                        + exception.getMessage());
            }
            return;
        }

        VehiclePosition position = nearest.get();
        double distanceMeters = distanceMeters(
                selection.stopLatitude(), selection.stopLongitude(),
                position.latitude(), position.longitude());
        System.out.printf(
                "Nearest line %s vehicle %s: %.0f m from %s (position age %d s, reported speed %.1f).%n",
                selection.line(),
                position.label(),
                distanceMeters,
                selection.stopName(),
                position.ageSeconds(),
                position.speed());
        try {
            mqtt.publishPosition(position.id(), distanceMeters);
        } catch (MqttException exception) {
            System.err.println("[mqtt] failed to publish tracker state: " + exception.getMessage());
        }
    }

    private static long requiredLong(JsonNode message, String field) {
        JsonNode value = message.path(field);
        if (!value.canConvertToLong()) {
            throw new IllegalArgumentException("missing numeric field '" + field + "'");
        }
        return value.asLong();
    }

    private static double requiredDouble(JsonNode message, String field) {
        JsonNode value = message.path(field);
        if (!value.isNumber() || !Double.isFinite(value.asDouble())) {
            throw new IllegalArgumentException("missing finite numeric field '" + field + "'");
        }
        return value.asDouble();
    }

    private static double distanceMeters(
            double latitude1, double longitude1, double latitude2, double longitude2) {
        double earthRadiusMeters = 6_371_000.0;
        double latitudeDelta = Math.toRadians(latitude2 - latitude1);
        double longitudeDelta = Math.toRadians(longitude2 - longitude1);
        double a = Math.sin(latitudeDelta / 2) * Math.sin(latitudeDelta / 2)
                + Math.cos(Math.toRadians(latitude1))
                * Math.cos(Math.toRadians(latitude2))
                * Math.sin(longitudeDelta / 2) * Math.sin(longitudeDelta / 2);
        return earthRadiusMeters * 2 * Math.atan2(Math.sqrt(a), Math.sqrt(1 - a));
    }

    private static String requiredEnvironment(String name) {
        String value = System.getenv(name);
        if (value == null || value.isBlank()) {
            throw new IllegalStateException(
                    "Set the " + name + " environment variable using the RabbitMQ credentials provided by your instructor.");
        }
        return value;
    }

    @Override
    public void close() throws IOException, TimeoutException {
        freshnessTask.shutdownNow();
        try {
            if (channel.isOpen()) {
                channel.close();
            }
        } finally {
            if (connection.isOpen()) {
                connection.close();
            }
        }
    }
}
