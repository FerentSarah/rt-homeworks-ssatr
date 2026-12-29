package ssatr.tracker;

record TrackerSelection(
        long routeId,
        String line,
        String routeName,
        long stopId,
        String stopName,
        double stopLatitude,
        double stopLongitude) {
}
