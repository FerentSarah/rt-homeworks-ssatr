package ssatr.tracker;

import java.time.Instant;

record VehiclePosition(
        long id,
        String label,
        long routeId,
        double latitude,
        double longitude,
        double speed,
        long ageSeconds,
        Instant receivedAt) {
}
