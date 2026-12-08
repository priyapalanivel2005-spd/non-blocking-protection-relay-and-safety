const test = require("node:test");
const assert = require("node:assert/strict");
const { parseTelemetry } = require("../server");

test("parses a valid relay telemetry message", () => {
  const reading = parseTelemetry(
    Buffer.from(
      JSON.stringify({
        voltage: 230.5,
        current: 1.25,
        state: "NORMAL",
        fault: "NO FAULT",
        relay: "CONNECTED",
      })
    )
  );

  assert.equal(reading.voltage, 230.5);
  assert.equal(reading.current, 1.25);
  assert.equal(reading.state, "NORMAL");
  assert.equal(reading.fault, "NO FAULT");
  assert.equal(reading.relay, "CONNECTED");
  assert.ok(Number.isFinite(Date.parse(reading.receivedAt)));
});

test("rejects sensor values outside the simulation ranges", () => {
  const payload = Buffer.from(
    JSON.stringify({
      voltage: 301,
      current: 1,
      state: "NORMAL",
      fault: "NO FAULT",
      relay: "CONNECTED",
    })
  );

  assert.throws(() => parseTelemetry(payload), /Voltage must be between/);
});

test("rejects unexpected protection state", () => {
  const payload = Buffer.from(
    JSON.stringify({
      voltage: 230,
      current: 1,
      state: "UNKNOWN",
      fault: "NO FAULT",
      relay: "CONNECTED",
    })
  );

  assert.throws(() => parseTelemetry(payload), /Unknown protection state/);
});
