var LOCATION_TIMEOUT_MS = 15000;
var LOCATION_MAX_AGE_MS = 5 * 60 * 1000;

function sendLatLon(lat, lon) {
  // Send as scaled int32 (1e6 -> ~0.11m precision). C side divides by 1e6.
  var payload = {
    LAT: Math.round(lat * 1e6),
    LON: Math.round(lon * 1e6)
  };
  Pebble.sendAppMessage(payload,
    function() { console.log("Sent location: " + lat + ", " + lon); },
    function(err) { console.log("AppMessage send failed: " + JSON.stringify(err)); }
  );
}

function sendLocationError(code) {
  Pebble.sendAppMessage({ LOC_ERR: code },
    function() {},
    function(err) { console.log("Error report send failed: " + JSON.stringify(err)); }
  );
}

function requestLocation() {
  if (!navigator.geolocation) {
    sendLocationError(1); // not supported
    return;
  }
  navigator.geolocation.getCurrentPosition(
    function(pos) { sendLatLon(pos.coords.latitude, pos.coords.longitude); },
    function(err) {
      console.log("Geolocation error " + err.code + ": " + err.message);
      sendLocationError(err.code || 99);
    },
    {
      enableHighAccuracy: false,
      timeout: LOCATION_TIMEOUT_MS,
      maximumAge: LOCATION_MAX_AGE_MS
    }
  );
}

Pebble.addEventListener("ready", function() {
  console.log("Smart Zmanim JS ready");
  requestLocation();
});

// Re-fetch when watch asks (it sends an empty AppMessage as a refresh trigger).
Pebble.addEventListener("appmessage", function() {
  requestLocation();
});
