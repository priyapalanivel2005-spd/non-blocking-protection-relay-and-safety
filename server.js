const http = require("node:http");
const fs = require("node:fs");
const path = require("node:path");
const mqtt = require("mqtt");

const HOST = "127.0.0.1";
const PORT = Number(process.env.PORT || 3000);
const MQTT_HOST = process.env.MQTT_HOST || "broker.hivemq.com";
const MQTT_PORT = Number(process.env.MQTT_PORT || 1883);
const MQTT_TOPIC =
  process.env.MQTT_TOPIC ||
  "protection-relay/83abfebf627b4be08b6311f2769bcc59/telemetry";
const HISTORY_LIMIT = 120;
const DASHBOARD_PATH = path.join(__dirname, "dashboard.html");
const PAGES_PATH = path.join(__dirname, "index.html");

const clients = new Set();
const history = [];
let latest = null;
let brokerConnected = false;
let brokerStatus = "Connecting to MQTT broker";
let dataError = null;

function parseTelemetry(payload) {
  let data;
  try {
    data = JSON.parse(payload.toString("utf8"));
  } catch (error) {
    throw new Error("MQTT message is not valid JSON");
  }

  if (!data || typeof data !== "object" || Array.isArray(data)) {
    throw new Error("MQTT message must be a JSON object");
  }

  if (
    typeof data.voltage !== "number" ||
    !Number.isFinite(data.voltage) ||
    data.voltage < 0 ||
    data.voltage > 300
  ) {
    throw new Error("Voltage must be between 0 and 300 V");
  }

  if (
    typeof data.current !== "number" ||
    !Number.isFinite(data.current) ||
    data.current < 0 ||
    data.current > 5
  ) {
    throw new Error("Current must be between 0 and 5 A");
  }

  const states = ["STARTUP", "NORMAL", "FAULT", "RECOVERY"];
  const faults = [
    "NO FAULT",
    "UNDERVOLTAGE",
    "OVERVOLTAGE",
    "OVERCURRENT",
  ];
  const relayStates = ["CONNECTED", "DISCONNECTED"];

  if (!states.includes(data.state)) {
    throw new Error("Unknown protection state");
  }
  if (!faults.includes(data.fault)) {
    throw new Error("Unknown fault value");
  }
  if (!relayStates.includes(data.relay)) {
    throw new Error("Unknown relay state");
  }

  return {
    voltage: data.voltage,
    current: data.current,
    state: data.state,
    fault: data.fault,
    relay: data.relay,
    receivedAt: new Date().toISOString(),
  };
}

function writeEvent(response, eventName, data) {
  response.write(`event: ${eventName}\n`);
  response.write(`data: ${JSON.stringify(data)}\n\n`);
}

function broadcast(eventName, data) {
  for (const response of clients) {
    writeEvent(response, eventName, data);
  }
}

function setBrokerStatus(connected, status) {
  brokerConnected = connected;
  brokerStatus = status;
  broadcast("status", {
    connected: brokerConnected,
    status: brokerStatus,
    dataError,
  });
}

const server = http.createServer((request, response) => {
  const requestUrl = new URL(request.url, `http://${HOST}:${PORT}`);

  if (
    request.method === "GET" &&
    (requestUrl.pathname === "/" || requestUrl.pathname === "/index.html")
  ) {
    const pagePath =
      requestUrl.pathname === "/index.html" ? PAGES_PATH : DASHBOARD_PATH;
    fs.readFile(pagePath, (error, page) => {
      if (error) {
        console.error(`Could not read ${pagePath}:`, error);
        response.writeHead(500, { "Content-Type": "text/plain; charset=utf-8" });
        response.end("Could not load dashboard page");
        return;
      }

      response.writeHead(200, {
        "Content-Type": "text/html; charset=utf-8",
        "Cache-Control": "no-store",
      });
      response.end(page);
    });
    return;
  }

  if (request.method === "GET" && requestUrl.pathname === "/api/health") {
    response.writeHead(200, { "Content-Type": "application/json; charset=utf-8" });
    response.end(
      JSON.stringify({
        ok: true,
        brokerConnected,
        brokerStatus,
        hasTelemetry: latest !== null,
        topic: MQTT_TOPIC,
      })
    );
    return;
  }

  if (request.method === "GET" && requestUrl.pathname === "/api/events") {
    response.writeHead(200, {
      "Content-Type": "text/event-stream; charset=utf-8",
      "Cache-Control": "no-cache, no-transform",
      Connection: "keep-alive",
      "X-Accel-Buffering": "no",
    });
    response.write(
      `event: snapshot\ndata: ${JSON.stringify({
        connected: brokerConnected,
        status: brokerStatus,
        dataError,
        latest,
        history,
      })}\n\n`
    );
    clients.add(response);
    request.on("close", () => clients.delete(response));
    return;
  }

  response.writeHead(404, { "Content-Type": "text/plain; charset=utf-8" });
  response.end("Not found");
});

function start() {
  server.listen(PORT, HOST, () => {
    console.log(`Dashboard: http://${HOST}:${PORT}`);
    console.log(`MQTT broker: ${MQTT_HOST}:${MQTT_PORT}`);
    console.log(`MQTT topic: ${MQTT_TOPIC}`);
  });

  const mqttClient = mqtt.connect(`mqtt://${MQTT_HOST}:${MQTT_PORT}`, {
    clientId: `relay-dashboard-${process.pid}`,
    clean: true,
    connectTimeout: 10000,
    reconnectPeriod: 3000,
    keepalive: 30,
  });

  mqttClient.on("connect", () => {
    setBrokerStatus(true, "Connected to MQTT broker; subscribing for telemetry");
    mqttClient.subscribe(MQTT_TOPIC, { qos: 0 }, (error) => {
      if (error) {
        setBrokerStatus(false, `MQTT subscription failed: ${error.message}`);
        console.error("MQTT subscription failed:", error.message);
        return;
      }

      setBrokerStatus(true, "Connected to MQTT broker; waiting for Wokwi telemetry");
      console.log(`Subscribed to ${MQTT_TOPIC}`);
    });
  });

  mqttClient.on("reconnect", () => {
    setBrokerStatus(false, "Reconnecting to MQTT broker");
  });

  mqttClient.on("offline", () => {
    setBrokerStatus(false, "MQTT broker is offline; reconnecting automatically");
  });

  mqttClient.on("error", (error) => {
    setBrokerStatus(false, `MQTT error: ${error.message}`);
    console.error("MQTT error:", error.message);
  });

  mqttClient.on("message", (topic, payload) => {
    if (topic !== MQTT_TOPIC) {
      return;
    }

    try {
      latest = parseTelemetry(payload);
      history.push(latest);
      if (history.length > HISTORY_LIMIT) {
        history.shift();
      }
      dataError = null;
      broadcast("telemetry", { latest, history });
    } catch (error) {
      dataError = error.message;
      broadcast("status", {
        connected: brokerConnected,
        status: brokerStatus,
        dataError,
      });
      console.error("Rejected MQTT telemetry:", error.message);
    }
  });

  const heartbeat = setInterval(() => {
    for (const response of clients) {
      response.write(": keepalive\n\n");
    }
  }, 20000);

  function shutdown() {
    clearInterval(heartbeat);
    for (const response of clients) {
      response.end();
    }
    mqttClient.end(true, () => server.close());
  }

  process.on("SIGINT", shutdown);
  process.on("SIGTERM", shutdown);
}

if (require.main === module) {
  start();
}

module.exports = { parseTelemetry };
