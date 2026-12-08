# Wokwi protection relay live dashboard

This is a small local Node.js dashboard. It subscribes to MQTT telemetry from
the Wokwi ESP32 simulation and displays voltage, current, protection state,
active fault, and relay status. It never sends commands to the relay.

The Wokwi `diagram.json` is unchanged. No wiring changes are required.

## Run locally

Install Node.js, then open PowerShell in this project folder:

```powershell
npm install
npm start
```

Open `http://127.0.0.1:3000`. Keep the terminal and Wokwi simulation running
while you want live readings. After restarting Windows, run `npm start` again.

## Use the public GitHub Pages dashboard

The GitHub Pages URL serves `index.html`, which connects directly to HiveMQ
using secure MQTT over WebSockets. GitHub Pages is static hosting; it cannot run
the Node.js `server.js` subscriber. The local dashboard and Pages dashboard both
use the same MQTT topic.

After pushing changes to the `main` branch, wait for the Pages deployment to
finish, then open
`https://priyapalanivel2005-spd.github.io/non-blocking-protection-relay-and-safety/`.

## Connect Wokwi

1. In Wokwi's Library Manager, add `PubSubClient@2.8.0`.
2. Replace the Wokwi sketch with the updated contents of project file `c`.
   Do not edit `diagram.json`.
3. Run the simulation and open its Serial Monitor. Confirm it prints
   `[WiFi] Connected`, `[MQTT] Connected to broker`, and
   `[MQTT] First telemetry published`.
4. The dashboard should then show fresh readings automatically.

The dashboard subscribes to `protection-relay/83abfebf627b4be08b6311f2769bcc59/telemetry`
on `broker.hivemq.com:1883`, matching the sketch. If you change the broker or
topic, set `MQTT_HOST`, `MQTT_PORT`, or `MQTT_TOPIC` before `npm start`, and
update the matching setting in the sketch.

## Scope and reliability

This uses HiveMQ's public, unencrypted broker for simulation data. The topic is
public and the broker is not a guaranteed long-term service. Do not send private
data or use this dashboard to monitor or control real electrical equipment.
The browser reconnects to the local server automatically; the server reconnects
to MQTT automatically and keeps the most recent 120 samples in memory.
