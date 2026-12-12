#!/usr/bin/env python3
"""Deterministic unit, mock-HTTP, and C99 UDP integration tests for qnx/weather_ingress."""

from __future__ import annotations

import http.server
import json
import os
import socket
import subprocess
import sys
import threading
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
PROTOCOL_DIR = REPO / "protocol" / "v1"

for p in (HERE, PROTOCOL_DIR):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import validator  # noqa: E402
import weather_ingress as wx  # noqa: E402

KEYRING = validator.load_json(PROTOCOL_DIR / "fixtures" / "test_keyring.json")
WX_SECRET = KEYRING["test-weather-adapter"]["secret"]


class _MockAmbientHandler(http.server.BaseHTTPRequestHandler):
    mode = "fresh"
    stall_seconds = 2.0
    now_epoch_s = 1_763_676_000.0

    def log_message(self, format: str, *args: object) -> None:
        return

    def do_GET(self) -> None:
        if self.mode == "stall":
            time.sleep(self.stall_seconds)
            try:
                self.send_response(200)
                self.end_headers()
                self.wfile.write(b"[]")
            except OSError:
                pass
            return

        if self.mode == "redirect":
            self.send_response(302)
            self.send_header("Location", "http://127.0.0.1:9/leak")
            self.end_headers()
            return

        if self.mode == "truncated":
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", "500")
            self.end_headers()
            self.wfile.write(b'[{"info":')
            return

        if self.mode == "missing":
            payload = [{"info": {"name": "SomeOtherStation"}, "lastData": {"tempf": 70.0, "humidity": 50}}]
        elif self.mode == "undated":
            payload = [{"info": {"name": "DowntownHalifax"}, "lastData": {"tempf": 52.16, "humidity": 74}}]
        elif self.mode == "stale":
            # 25 minutes old (> 10 minute TTL)
            obs_ms = int((self.now_epoch_s - 1500) * 1000)
            payload = [
                {
                    "info": {"name": "DowntownHalifax"},
                    "lastData": {
                        "dateutc": obs_ms,
                        "tempf": 52.16,  # 11.2 C
                        "humidity": 74,
                        "feelsLike": 50.72,
                        "dewPoint": 44.24,
                        "baromrelin": 29.92,
                    },
                }
            ]
        else:
            obs_ms = int((self.now_epoch_s - 15) * 1000)
            payload = [
                {
                    "info": {"name": "DowntownHalifax"},
                    "lastData": {
                        "dateutc": obs_ms,
                        "tempf": 52.16,  # 11.2 C
                        "humidity": 74,
                        "feelsLike": 50.72,
                        "dewPoint": 44.24,
                        "baromrelin": 29.92,
                    },
                }
            ]

        body = json.dumps(payload).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class WeatherIngressTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _MockAmbientHandler)
        cls.server.daemon_threads = True
        cls.port = cls.server.server_address[1]
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.api_url = f"http://127.0.0.1:{cls.port}/v1/devices"

    @classmethod
    def tearDownClass(cls) -> None:
        cls.server.shutdown()
        cls.server.server_close()

    def _new_agent(self) -> wx.WeatherIngressAgent:
        return wx.WeatherIngressAgent(
            key_id="test-weather-adapter",
            secret=WX_SECRET,
            boot_id="wx-test-boot-1",
        )

    def test_fresh_station_reading_matches_protocol_v1_and_c99_ingress(self) -> None:
        _MockAmbientHandler.mode = "fresh"
        last_data = wx.fetch_ambient_station(
            self.api_url, "dummy-app-key", "dummy-station-key", "DowntownHalifax", 2.0
        )
        self.assertIsNotNone(last_data)

        agent = self._new_agent()
        msg, wire = agent.build_observation(
            last_data, wall_now_s=_MockAmbientHandler.now_epoch_s, mono_now_ms=50_000
        )
        self.assertEqual(validator.validate_message(msg, KEYRING), [])
        self.assertEqual(msg["quality"], "ok")
        self.assertEqual(msg["readings"]["temp_c"], 11.2)
        self.assertEqual(msg["readings"]["humidity_pct"], 74)
        self.assertEqual(msg["sent_mono_ms"] - msg["observed_mono_ms"], 15_000)

        # Verify zero credential leakage in wire payload.
        wire_text = wire.decode("utf-8")
        self.assertNotIn("dummy-app-key", wire_text)
        self.assertNotIn("dummy-station-key", wire_text)
        self.assertNotIn(WX_SECRET, wire_text)

        ingress_bin = REPO / "qnx" / "ingress" / "build" / "clawx_sensor_ingress"
        if not ingress_bin.is_file():
            self.skipTest("qnx/ingress/build/clawx_sensor_ingress not built yet")

        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        probe.bind(("127.0.0.1", 0))
        udp_port = probe.getsockname()[1]
        probe.close()

        env = dict(os.environ)
        env["CLAWX_TEST_WX_SECRET"] = WX_SECRET
        proc = subprocess.Popen(
            [
                str(ingress_bin),
                "--bind",
                "127.0.0.1",
                "--port",
                str(udp_port),
                "--peer",
                "adapter.weather.downtown",
                "--entity",
                "outdoor.halifax.downtown",
                "--key-id",
                "test-weather-adapter",
                "--secret-env",
                "CLAWX_TEST_WX_SECRET",
                "--poll-ms",
                "1500",
                "--once",
            ],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            ready_line = proc.stderr.readline() if proc.stderr else ""
            self.assertIn("listening udp=", ready_line)
            wx.send_udp("127.0.0.1", udp_port, wire)
            _, rest_stderr = proc.communicate(timeout=3.0)
            stderr_out = ready_line + rest_stderr
        finally:
            if proc.poll() is None:
                proc.kill()
        self.assertEqual(proc.returncode, 0, stderr_out)
        self.assertIn("temp_mc=11200", stderr_out)

    def test_stale_station_reading_preserves_age_past_ttl(self) -> None:
        _MockAmbientHandler.mode = "stale"
        last_data = wx.fetch_ambient_station(
            self.api_url, "dummy-app-key", "dummy-station-key", "DowntownHalifax", 2.0
        )
        self.assertIsNotNone(last_data)

        agent = self._new_agent()
        # Simulate early boot (mono_now_ms=500) while station data is 25 minutes old (1,500,000 ms).
        msg, _ = agent.build_observation(
            last_data, wall_now_s=_MockAmbientHandler.now_epoch_s, mono_now_ms=500
        )
        self.assertEqual(validator.validate_message(msg, KEYRING), [])
        age_ms = msg["sent_mono_ms"] - msg["observed_mono_ms"]
        self.assertEqual(age_ms, 1_500_000)
        self.assertGreater(age_ms, msg["freshness_ttl_ms"])

        tracker = validator.FixtureReplayTracker(keyring=KEYRING)
        res = tracker.ingest_observation(msg, now_mono_ms=msg["sent_mono_ms"])
        self.assertEqual(res["status"], "stale")
        self.assertEqual(res["reason"], "freshness_ttl_expired")
        self.assertFalse(res["counts_as_cooling"])
        self.assertFalse(res["suppresses_indoor_alert"])

    def test_missing_and_undated_station_emit_unavailable(self) -> None:
        agent = self._new_agent()

        _MockAmbientHandler.mode = "missing"
        last_data = wx.fetch_ambient_station(
            self.api_url, "dummy-app-key", "dummy-station-key", "DowntownHalifax", 2.0
        )
        self.assertIsNone(last_data)
        msg, _ = agent.build_observation(
            last_data, wall_now_s=_MockAmbientHandler.now_epoch_s, mono_now_ms=10_000
        )
        self.assertEqual(validator.validate_message(msg, KEYRING), [])
        self.assertEqual(msg["quality"], "unavailable")
        self.assertEqual(msg["readings"], {})

        # Station with missing/invalid timestamp must NEVER fabricate fresh age_ms=0.
        _MockAmbientHandler.mode = "undated"
        undated = wx.fetch_ambient_station(
            self.api_url, "dummy-app-key", "dummy-station-key", "DowntownHalifax", 2.0
        )
        self.assertIsNotNone(undated)
        msg2, _ = agent.build_observation(
            undated, wall_now_s=_MockAmbientHandler.now_epoch_s, mono_now_ms=11_000
        )
        self.assertEqual(validator.validate_message(msg2, KEYRING), [])
        self.assertEqual(msg2["quality"], "unavailable")
        self.assertEqual(msg2["readings"], {})
        future = {"tempf": 85, "humidity": 42, "dateutc": int((_MockAmbientHandler.now_epoch_s + 86400) * 1000)}
        msg3, _ = agent.build_observation(future, wall_now_s=_MockAmbientHandler.now_epoch_s, mono_now_ms=12000)
        self.assertEqual(msg3["quality"], "unavailable")

    def test_redirect_and_truncated_http_do_not_crash_or_leak(self) -> None:
        _MockAmbientHandler.mode = "redirect"
        self.assertIsNone(
            wx.fetch_ambient_station(
                self.api_url, "dummy-app-key", "dummy-station-key", "DowntownHalifax", 2.0
            )
        )

        _MockAmbientHandler.mode = "truncated"
        self.assertIsNone(
            wx.fetch_ambient_station(
                self.api_url, "dummy-app-key", "dummy-station-key", "DowntownHalifax", 2.0
            )
        )

    def test_stalled_http_fetch_times_out_within_budget(self) -> None:
        _MockAmbientHandler.mode = "stall"
        _MockAmbientHandler.stall_seconds = 1.5
        t0 = time.monotonic()
        last_data = wx.fetch_ambient_station(
            self.api_url, "dummy-app-key", "dummy-station-key", "DowntownHalifax", 0.2
        )
        elapsed = time.monotonic() - t0
        self.assertIsNone(last_data)
        self.assertLess(elapsed, 0.9)

        agent = self._new_agent()
        msg, _ = agent.build_observation(
            last_data, wall_now_s=_MockAmbientHandler.now_epoch_s, mono_now_ms=20_000
        )
        self.assertEqual(validator.validate_message(msg, KEYRING), [])
        self.assertEqual(msg["quality"], "unavailable")


if __name__ == "__main__":
    unittest.main()
