package ssatr.tracker;

import com.fasterxml.jackson.databind.JsonNode;
import org.eclipse.paho.client.mqttv3.MqttException;

import java.io.IOException;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Scanner;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeoutException;

public final class BusTrackerApp {
    private static final String DEFAULT_API_URL =
            "https://control.aut.utcluj.ro/publictransport/api";

    private BusTrackerApp() {
    }

    public static void main(String[] args)
            throws IOException, InterruptedException, TimeoutException, MqttException {
        String apiKey = requiredEnvironment("CTP_API_KEY");
        String apiUrl = environmentOrDefault("CTP_API_BASE_URL", DEFAULT_API_URL);
        CtpApiClient api = new CtpApiClient(apiUrl, apiKey);

        try (Scanner input = new Scanner(System.in)) {
            TrackerSelection selection = selectRouteAndStop(api, input);
            System.out.printf(
                    "Selected line %s (%s), stop %s [%d] at %.6f, %.6f.%n",
                    selection.line(),
                    selection.routeName(),
                    selection.stopName(),
                    selection.stopId(),
                    selection.stopLatitude(),
                    selection.stopLongitude());
            runLiveTracking(selection);
        }
    }

    private static void runLiveTracking(TrackerSelection selection)
            throws IOException, TimeoutException, InterruptedException, MqttException {
        MqttBridge mqtt = new MqttBridge(selection);
        VehicleTracker tracker;
        try {
            tracker = new VehicleTracker(selection, mqtt);
        } catch (IOException | TimeoutException exception) {
            mqtt.close();
            throw exception;
        }
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            try {
                tracker.close();
                mqtt.close();
            } catch (Exception exception) {
                System.err.println("Failed to close tracker connections: " + exception.getMessage());
            }
        }, "rabbitmq-shutdown"));
        tracker.start();
        new CountDownLatch(1).await();
    }

    static TrackerSelection selectRouteAndStop(CtpApiClient api, Scanner input)
            throws IOException, InterruptedException {
        JsonNode linesResponse = api.fetchLines();
        JsonNode lines = linesResponse.path("lines");
        if (!lines.isArray() || lines.isEmpty()) {
            throw new IOException("CTP API response did not contain any lines.");
        }

        JsonNode selectedRoute = chooseRouteByLabel(lines, input);
        long routeId = requiredLong(selectedRoute, "route_id", "selected line");
        String line = selectedRoute.path("line").asText("?");
        String routeName = selectedRoute.path("name").asText("");

        JsonNode routeResponse = api.fetchRoute(routeId);
        Map<Long, JsonNode> stopsById = new LinkedHashMap<>();
        JsonNode directions = routeResponse.path("directions");
        if (directions.isArray()) {
            for (JsonNode direction : directions) {
                JsonNode stops = direction.path("stops");
                if (!stops.isArray()) {
                    continue;
                }
                for (JsonNode stop : stops) {
                    if (stop.path("id").canConvertToLong()
                            && stop.path("name").isTextual()
                            && stop.path("lat").isNumber()
                            && stop.path("lon").isNumber()) {
                        stopsById.putIfAbsent(stop.path("id").asLong(), stop);
                    }
                }
            }
        }
        if (stopsById.isEmpty()) {
            throw new IOException("CTP API returned no usable stops for route_id " + routeId);
        }

        JsonNode selectedStop = chooseStopById(stopsById, input, line);
        return new TrackerSelection(
                routeId,
                line,
                routeName,
                requiredLong(selectedStop, "id", "selected stop"),
                selectedStop.path("name").asText(),
                selectedStop.path("lat").asDouble(),
                selectedStop.path("lon").asDouble());
    }

    private static JsonNode chooseRouteByLabel(JsonNode lines, Scanner input) throws IOException {
        while (true) {
            System.out.print("Enter line label (for example 25N): ");
            String requestedLine = input.nextLine().trim();
            if (requestedLine.isEmpty()) {
                System.out.println("Enter a line label.");
                continue;
            }

            JsonNode match = null;
            int matchCount = 0;
            for (JsonNode route : lines) {
                if (route.path("line").asText().trim().equalsIgnoreCase(requestedLine)) {
                    match = route;
                    matchCount++;
                }
            }

            if (matchCount == 1) {
                return match;
            }
            if (matchCount == 0) {
                System.out.printf("No line labeled '%s' was found. Try again.%n", requestedLine);
                continue;
            }

            JsonNode[] matchingRoutes = new JsonNode[matchCount];
            int nextIndex = 0;
            for (JsonNode route : lines) {
                if (route.path("line").asText().trim().equalsIgnoreCase(requestedLine)) {
                    matchingRoutes[nextIndex++] = route;
                }
            }
            System.out.printf("Line %s has multiple routes:%n", requestedLine);
            for (int i = 0; i < matchingRoutes.length; i++) {
                System.out.printf("%d) %s (route_id=%s)%n",
                        i + 1,
                        matchingRoutes[i].path("name").asText(""),
                        matchingRoutes[i].path("route_id").asText("?"));
            }
            return matchingRoutes[chooseIndex(
                    matchingRoutes.length, input, "Choose the matching route: ")];
        }
    }

    private static JsonNode chooseStopById(
            Map<Long, JsonNode> stopsById, Scanner input, String line) {
        while (true) {
            System.out.printf("Enter the stop ID for line %s: ", line);
            String value = input.nextLine().trim();
            try {
                long stopId = Long.parseLong(value);
                JsonNode stop = stopsById.get(stopId);
                if (stop != null) {
                    return stop;
                }
            } catch (NumberFormatException ignored) {
                // Invalid IDs are handled by displaying the prompt again.
            }
            System.out.println("That stop ID is not on the selected line. Try again.");
        }
    }

    private static int chooseIndex(int choiceCount, Scanner input, String prompt) {
        while (true) {
            System.out.print(prompt);
            String value = input.nextLine().trim();
            try {
                int index = Integer.parseInt(value) - 1;
                if (index >= 0 && index < choiceCount) {
                    return index;
                }
            } catch (NumberFormatException ignored) {
                // Invalid user input is handled by displaying the prompt again.
            }
            System.out.printf("Enter a number from 1 to %d.%n", choiceCount);
        }
    }

    private static long requiredLong(JsonNode node, String field, String description)
            throws IOException {
        JsonNode value = node.path(field);
        if (!value.canConvertToLong()) {
            throw new IOException("CTP API response is missing numeric " + field
                    + " for " + description + ".");
        }
        return value.asLong();
    }

    private static String requiredEnvironment(String name) {
        String value = System.getenv(name);
        if (value == null || value.isBlank()) {
            throw new IllegalStateException(
                    "Set the " + name + " environment variable using the credential provided by your instructor.");
        }
        return value;
    }

    private static String environmentOrDefault(String name, String fallback) {
        String value = System.getenv(name);
        return value == null || value.isBlank() ? fallback : value;
    }
}
