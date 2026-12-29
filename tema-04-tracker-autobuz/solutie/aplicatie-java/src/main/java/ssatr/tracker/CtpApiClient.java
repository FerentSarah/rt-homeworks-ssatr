package ssatr.tracker;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;

import java.io.IOException;
import java.net.URI;
import java.net.http.HttpClient;
import java.net.http.HttpRequest;
import java.net.http.HttpResponse;
import java.time.Duration;

final class CtpApiClient {
    private static final ObjectMapper JSON = new ObjectMapper();

    private final HttpClient http;
    private final String baseUrl;
    private final String apiKey;

    CtpApiClient(String baseUrl, String apiKey) {
        this.http = HttpClient.newBuilder()
                .connectTimeout(Duration.ofSeconds(10))
                .build();
        this.baseUrl = baseUrl.endsWith("/")
                ? baseUrl.substring(0, baseUrl.length() - 1)
                : baseUrl;
        this.apiKey = apiKey;
    }

    JsonNode fetchLines() throws IOException, InterruptedException {
        return get("/lines");
    }

    JsonNode fetchRoute(long routeId) throws IOException, InterruptedException {
        return get("/line?route_id=" + routeId);
    }

    private JsonNode get(String path) throws IOException, InterruptedException {
        HttpRequest request = HttpRequest.newBuilder(URI.create(baseUrl + path))
                .timeout(Duration.ofSeconds(20))
                .header("Accept", "application/json")
                .header("X-API-Key", apiKey)
                .GET()
                .build();

        HttpResponse<String> response = http.send(request, HttpResponse.BodyHandlers.ofString());
        if (response.statusCode() < 200 || response.statusCode() >= 300) {
            throw new IOException("CTP API returned HTTP " + response.statusCode()
                    + " for " + path + ": " + response.body());
        }

        try {
            return JSON.readTree(response.body());
        } catch (IOException exception) {
            throw new IOException("CTP API returned invalid JSON for " + path, exception);
        }
    }
}
