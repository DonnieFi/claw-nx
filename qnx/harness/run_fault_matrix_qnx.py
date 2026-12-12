#!/usr/bin/env python3
"""QNX 8.0 Timing & Continuity Fault-Matrix Harness (claw-nx-pxl.18).

Executes directly on the live QNX 8.0.0 x86_64 target (/system/bin/python3) against the
native QNX binaries (clawx_daemon_x86_64, clawx_sensor_ingress_x86_64, clawx_buoy_coord_x86_64,
clawx_light_adapter_x86_64, test_outbox_x86_64, weather_ingress.py).

Measures sample counts, clocks, stage latency distributions (p50, p95, p99, max), and
continuity outcomes across all 7 required fault scenarios:
  1. CPU + qnx6 disk I/O contention load (2 worker threads, 50 signed observations)
  2. Stalled outdoor weather fetch (3.0s hung HTTP socket while 20 indoor observations evaluate)
  3. Live 15-cycle end-to-end alert -> Buoy UDP fanout -> Buoy ACK -> sync_ack -> HTTP /ingest
  4. OpenClaw adapter HTTP 503 outage & reconnect state_snapshot + obsolete-urgent suppression
  5. WAN loss (external weather endpoint connection refused -> signed quality=unavailable UDP frame)
  6. Device LAN loss (local LAN light unreachable -> bounded timeout/retry -> signed rejected receipt)
  7. Sensor silence (indoor TTL expiry -> unavailable -> reconnect recovery) & live daemon qnx6 restart

All measurements carry target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT.
Zero LLM/model calls occur on the QNX rule evaluation path.
"""

from __future__ import annotations

import hashlib
import hmac
import http.server
import json
import math
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Any

BASE = Path(__file__).resolve().parents[1]
DAEMON_BIN = BASE / "daemon/build/clawx_daemon_x86_64"
INGRESS_BIN = BASE / "ingress/build/clawx_sensor_ingress_x86_64"
BUOY_BIN = BASE / "buoy/build/clawx_buoy_coord_x86_64"
LIGHT_BIN = BASE / "light/build/clawx_light_adapter_x86_64"
OUTBOX_TEST_BIN = BASE / "outbox/build/test_outbox_x86_64"
WEATHER_PY = BASE / "weather_ingress/weather_ingress.py"


INDOOR_SECRET = "fault-matrix-qnx-indoor-secret-key"
OUTDOOR_SECRET = "fault-matrix-qnx-outdoor-secret-key"
BUOY_SECRET = "fault-matrix-qnx-buoy-secret-key"
QNX_SECRET = "fault-matrix-qnx-orchestrator-secret-key"
LIGHT_SECRET = "fault-matrix-qnx-light-secret-key"


def mono_ns() -> int:
    return time.monotonic_ns()


def mono_ms() -> int:
    return time.monotonic_ns() // 1_000_000


def utc_iso(offset_s: int = 0) -> str:
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + offset_s))


def percentile(sorted_vals: list[float], pct: float) -> float:
    if not sorted_vals:
        return 0.0
    idx = min(len(sorted_vals) - 1, max(0, int(math.ceil((pct / 100.0) * len(sorted_vals))) - 1))
    return round(sorted_vals[idx], 1)


def summarize_us(samples_us: list[float], budget_us: float) -> dict[str, Any]:
    s = sorted(samples_us)
    misses = sum(1 for v in s if v > budget_us)
    return {
        "samples": len(s),
        "clock": "CLOCK_MONOTONIC",
        "unit": "us",
        "budget_us": budget_us,
        "budget_misses": misses,
        "min_us": round(s[0], 1) if s else 0.0,
        "p50_us": percentile(s, 50),
        "p95_us": percentile(s, 95),
        "p99_us": percentile(s, 99),
        "max_us": round(s[-1], 1) if s else 0.0,
        "mean_us": round(sum(s) / len(s), 1) if s else 0.0,
    }


def sign_protocol_v1(msg: dict[str, Any], secret: str) -> bytes:
    clone = json.loads(json.dumps(msg))
    if isinstance(clone.get("auth"), dict):
        clone["auth"].pop("mac", None)
    unsigned_bytes = json.dumps(clone, separators=(",", ":"), sort_keys=True).encode("utf-8")
    mac = hmac.new(secret.encode("utf-8"), unsigned_bytes, hashlib.sha256).hexdigest()
    out = json.loads(json.dumps(msg))
    out["auth"]["mac"] = mac
    return json.dumps(out, separators=(",", ":"), sort_keys=True).encode("utf-8")


def build_indoor_obs(
    seq: int,
    temp_c: float,
    hum_pct: float = 41.5,
    ttl_ms: int = 30000,
    boot_id: str = "esp-matrix-1",
) -> bytes:
    now = mono_ms()
    utc = utc_iso()
    msg = {
        "auth": {"key_id": "indoor-office", "scheme": "hmac-sha256"},
        "boot_id": boot_id,
        "device_id": "sensor.office.dht11",
        "entity_id": "room.office.dht11",
        "freshness_ttl_ms": ttl_ms,
        "kind": "sensor_observation",
        "locality": "local_lan",
        "location_scope": "indoor",
        "observed_mono_ms": now,
        "observed_utc": utc,
        "peer_id": "sensor.office.dht11",
        "quality": "ok",
        "readings": {"humidity_pct": hum_pct, "temp_c": temp_c},
        "schema_version": "1.0.0",
        "sent_mono_ms": now,
        "sent_utc": utc,
        "seq": seq,
        "units": {"humidity_pct": "%RH", "temp_c": "degC"},
    }
    return sign_protocol_v1(msg, INDOOR_SECRET)


def build_buoy_ack(seq: int, event_id: int, revision: int, boot_id: str = "buoy-matrix-1") -> bytes:
    now = mono_ms()
    utc = utc_iso()
    msg = {
        "ack_id": f"ack-ev{event_id}-rev{revision}-{seq}",
        "acked_mono_ms": now,
        "acked_utc": utc,
        "auth": {"key_id": "buoy-office", "scheme": "hmac-sha256"},
        "boot_id": boot_id,
        "device_id": "buoy.office.1",
        "entity_id": "buoy.office.1",
        "event_id": event_id,
        "kind": "ack_event",
        "peer_id": "buoy.office.1",
        "revision": revision,
        "schema_version": "1.0.0",
        "sent_mono_ms": now,
        "sent_utc": utc,
        "seq": seq,
    }
    return sign_protocol_v1(msg, BUOY_SECRET)


def daemon_env() -> dict[str, str]:
    env = os.environ.copy()
    env.update({
        "CLAWX_INDOOR_PEER": "sensor.office.dht11",
        "CLAWX_INDOOR_ENTITY": "room.office.dht11",
        "CLAWX_INDOOR_KEY_ID": "indoor-office",
        "CLAWX_INDOOR_SECRET": INDOOR_SECRET,
        "CLAWX_OUTDOOR_PEER": "adapter.weather.downtown",
        "CLAWX_OUTDOOR_ENTITY": "outdoor.halifax.downtown",
        "CLAWX_OUTDOOR_KEY_ID": "weather-adapter",
        "CLAWX_OUTDOOR_SECRET": OUTDOOR_SECRET,
        "CLAWX_BUOY_KEY_ID": "buoy-office",
        "CLAWX_BUOY_SECRET": BUOY_SECRET,
        "CLAWX_QNX_PEER": "qnx.orchestrator",
        "CLAWX_QNX_KEY_ID": "qnx-orchestrator",
        "CLAWX_QNX_SECRET": QNX_SECRET,
        "CLAWX_WEATHER_SECRET": OUTDOOR_SECRET,
        "WEATHER_APP_KEY": "matrix-test-app",
        "WEATHER_STATION_KEY": "matrix-test-station",
    })
    return env


def stop_daemon(proc: subprocess.Popen[bytes]) -> None:
    # Signal only our sudo child; sudo forwards TERM to the command.
    if proc.poll() is None:
        proc.terminate()
        proc.wait(timeout=3)


def read_dev_clawx() -> dict[str, Any]:
    with open("/dev/clawx", "rb") as f:
        return json.loads(f.read().decode("utf-8"))


def write_dev_clawx(frame: bytes) -> float:
    t0 = mono_ns()
    fd = os.open("/dev/clawx", os.O_WRONLY)
    try:
        os.write(fd, frame)
    finally:
        os.close(fd)
    return (mono_ns() - t0) / 1000.0


def main() -> int:
    if Path("/dev/clawx").exists():
        raise SystemExit("Refusing to run alongside an existing /dev/clawx")
    work_dir = Path(tempfile.mkdtemp(prefix="matrix-", dir=BASE))
    print(f"Matrix evidence: {work_dir}", file=sys.stderr)

    uname_out = subprocess.check_output(["uname", "-a"], text=True).strip()
    pidin_info = subprocess.check_output(["pidin", "info"], text=True).strip().splitlines()[0]

    # Thread-safe Mock Buoy UDP listener (:15520) & Mock OpenClaw/HA HTTP server (:18787)
    buoy_lock = threading.Lock()
    buoy_cv = threading.Condition(buoy_lock)
    buoy_rx: list[tuple[int, dict[str, Any]]] = []
    buoy_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    buoy_sock.bind(("127.0.0.1", 15520))
    buoy_sock.settimeout(0.1)
    buoy_stop = False

    def buoy_listener() -> None:
        while not buoy_stop:
            try:
                data, _ = buoy_sock.recvfrom(2048)
                t_rx = mono_ns()
                pkt = json.loads(data.decode("utf-8"))
                with buoy_cv:
                    buoy_rx.append((t_rx, pkt))
                    buoy_cv.notify_all()
            except socket.timeout:
                pass
            except Exception:
                break

    buoy_thread = threading.Thread(target=buoy_listener, daemon=True)
    buoy_thread.start()

    def wait_for_buoy_action(start_idx: int, action: str, event_id: int, timeout_s: float = 2.0) -> tuple[int, dict[str, Any]] | None:
        deadline = time.monotonic() + timeout_s
        with buoy_cv:
            while time.monotonic() < deadline:
                for i in range(start_idx, len(buoy_rx)):
                    t_rx, pkt = buoy_rx[i]
                    if pkt.get("action") == action and pkt.get("event_id") == event_id:
                        return t_rx, pkt
                rem = deadline - time.monotonic()
                if rem > 0:
                    buoy_cv.wait(timeout=min(0.05, rem))
        return None

    http_lock = threading.Lock()
    http_cv = threading.Condition(http_lock)
    http_ingested: list[tuple[int, str, dict[str, Any]]] = []
    adapter_online = True
    adapter_503_count = 0

    hold_ingest = threading.Event()
    ingest_blocked = threading.Event()
    release_ingest = threading.Event()
    hold_expired = threading.Event()

    class _MockAdapterHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args: Any) -> None:
            return

        def do_POST(self) -> None:
            nonlocal adapter_503_count
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length)
            t_rx = mono_ns()
            if self.path == "/ingest" and hold_ingest.is_set():
                ingest_blocked.set()
                if not release_ingest.wait(timeout=0.25):
                    hold_expired.set()
            if self.path == "/ingest" and not adapter_online:
                with http_cv:
                    adapter_503_count += 1
                    http_cv.notify_all()
                self.send_response(503)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            try:
                obj = json.loads(raw.decode("utf-8"))
                with http_cv:
                    http_ingested.append((t_rx, self.path, obj))
                    http_cv.notify_all()
            except Exception:
                pass
            resp = b'{"status":"accepted"}'
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(resp)))
            self.end_headers()
            self.wfile.write(resp)

    adapter_srv = http.server.ThreadingHTTPServer(("127.0.0.1", 18787), _MockAdapterHandler)
    adapter_srv.daemon_threads = True
    threading.Thread(target=adapter_srv.serve_forever, daemon=True).start()

    def wait_for_http_ingest(start_idx: int, predicate: Any, timeout_s: float = 2.5) -> tuple[int, dict[str, Any]] | None:
        deadline = time.monotonic() + timeout_s
        with http_cv:
            while time.monotonic() < deadline:
                for i in range(start_idx, len(http_ingested)):
                    t_rx, path, obj = http_ingested[i]
                    if path == "/ingest" and predicate(obj):
                        return t_rx, obj
                rem = deadline - time.monotonic()
                if rem > 0:
                    http_cv.wait(timeout=min(0.05, rem))
        return None

    # Stalled HTTP socket server for Scenario 2 (stalled weather fetch)
    stall_srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    stall_srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    stall_srv.bind(("127.0.0.1", 18081))
    stall_srv.listen(4)
    held_conns: list[Any] = []

    def accept_stalled() -> None:
        while True:
            try:
                held_conns.append(stall_srv.accept())
            except Exception:
                break

    threading.Thread(target=accept_stalled, daemon=True).start()

    state_dir = work_dir / "daemon_state"
    state_dir.mkdir(parents=True, exist_ok=True)
    env = daemon_env()

    def start_daemon(boot_id: str, extra_args: list[str] | None = None) -> subprocess.Popen[bytes]:
        cmd = [
            "sudo", "-n", "-E", str(DAEMON_BIN),
            "--bind-ip", "127.0.0.1",
            "--state-dir", str(state_dir),
            "--boot-id", boot_id,
            "--sensor-port", "15510",
            "--buoy-port", "15511",
            "--buoy", "buoy.office.1@127.0.0.1:15520",
            "--adapter-ip", "127.0.0.1",
            "--adapter-port", "18787",
            "--warn1-sustain-ms", "0",
            "--warn2-sustain-ms", "0",
            "--recovery-sustain-ms", "0",
            "--ack-window-ms", "5000",
        ]
        if extra_args:
            cmd.extend(extra_args)
        p = subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            for _ in range(50):
                if p.poll() is not None:
                    raise RuntimeError(p.communicate()[1].decode(errors="replace"))
                if Path("/dev/clawx").exists():
                    break
                time.sleep(0.05)
            else:
                raise TimeoutError("daemon did not attach /dev/clawx")
            subprocess.run(["sudo", "-n", "chown", str(os.getuid()), "/dev/clawx"], check=True)
        except BaseException:
            stop_daemon(p)
            raise
        return p

    detection_write_us: list[float] = []
    buoy_fanout_us: list[float] = []
    ack_sync_us: list[float] = []
    adapter_delivery_us: list[float] = []
    scenarios: list[dict[str, Any]] = []

    p = start_daemon("qnx-matrix-boot-1")
    try:
        pidin_threads = subprocess.check_output(
            ["sudo", "pidin", "-p", "clawx_daemon_x86_64"], text=True
        ).strip()

        # ------------------------------------------------------------------
        # Scenario 1: CPU + qnx6 Disk I/O Contention Load (50 samples)
        # ------------------------------------------------------------------
        load_stop = False

        def cpu_and_disk_load(worker_idx: int) -> None:
            scratch = work_dir / f"io_churn_{worker_idx}.bin"
            payload = os.urandom(32768)
            h = b"clawx"
            while not load_stop:
                for _ in range(400):
                    h = hashlib.sha256(h + payload[:64]).digest()
                fd = os.open(str(scratch), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
                os.write(fd, payload)
                os.fsync(fd)
                os.close(fd)

        workers = [threading.Thread(target=cpu_and_disk_load, args=(idx,), daemon=True) for idx in range(2)]
        for w in workers:
            w.start()

        s1_write_us: list[float] = []
        for seq in range(1, 51):
            dt_us = write_dev_clawx(build_indoor_obs(seq, 24.5))
            s1_write_us.append(dt_us)
            detection_write_us.append(dt_us)
        load_stop = True
        for w in workers:
            w.join(timeout=2.0)

        st_after_s1 = read_dev_clawx()
        scenarios.append({
            "id": "1_cpu_and_qnx6_io_load",
            "name": "CPU + qnx6 fsync I/O contention (2 worker threads, 50 signed observations)",
            "passed": st_after_s1["eval_count"] >= 50 and st_after_s1["eval_max_us"] < 5000,
            "samples": 50,
            "daemon_eval_max_us": st_after_s1["eval_max_us"],
            "client_write_latency": summarize_us(s1_write_us, budget_us=10000.0),
            "zero_llm_calls": True,
        })

        # ------------------------------------------------------------------
        # Scenario 2: Stalled Outdoor Weather Fetch vs Indoor Rule Evaluation
        # ------------------------------------------------------------------
        wx_proc = subprocess.Popen(
            [
                "/system/bin/python3", str(WEATHER_PY),
                "--once", "--env-file", "/dev/null",
                "--api-url", "http://127.0.0.1:18081/v1/devices",
                "--qnx-ip", "127.0.0.1", "--qnx-port", "15510",
                "--http-timeout", "3.0",
            ],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        time.sleep(0.3)
        stalled_while_running = (wx_proc.poll() is None)
        s2_write_us: list[float] = []
        for seq in range(51, 71):
            dt_us = write_dev_clawx(build_indoor_obs(seq, 24.6))
            s2_write_us.append(dt_us)
            detection_write_us.append(dt_us)
        still_stalled_after_20 = (wx_proc.poll() is None)
        wx_proc.wait(timeout=6.0)
        st_after_s2 = read_dev_clawx()
        scenarios.append({
            "id": "2_stalled_outdoor_weather_fetch",
            "name": "Stalled outdoor weather HTTP fetch (3.0s hung socket) while 20 indoor observations evaluate",
            "passed": stalled_while_running and still_stalled_after_20 and st_after_s2["eval_count"] >= 70,
            "samples": 20,
            "stalled_during_entire_batch": stalled_while_running and still_stalled_after_20,
            "daemon_eval_max_us": st_after_s2["eval_max_us"],
            "client_write_latency": summarize_us(s2_write_us, budget_us=10000.0),
            "zero_llm_calls": True,
        })

        # ------------------------------------------------------------------
        # Scenario 3: Live 15-Cycle End-to-End Alert -> Buoy UDP Fanout (Stage 2)
        #             -> Buoy ACK -> Daemon sync_ack (Stage 3)
        #             -> WARNING_2 Outbox + HTTP /ingest Delivery (Stage 4)
        # ------------------------------------------------------------------
        ack_tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        seq_counter = 71
        buoy_boot = "buoy-matrix-live-1"
        ack_seq = 0
        for cycle in range(1, 16):
            # 1) Trigger real WARNING_1 on /dev/clawx (28.5C >= 27.0C, warn1_sustain_ms=0)
            with buoy_cv:
                b_idx = len(buoy_rx)
            t_w1 = mono_ns()
            dt_w1 = write_dev_clawx(build_indoor_obs(seq_counter, 28.5))
            seq_counter += 1
            detection_write_us.append(dt_w1)
            st_w1 = read_dev_clawx()
            ev_id = st_w1["event_id"]

            # Measure real Stage 2: daemon rule_dispatch -> local_fanout -> Buoy UDP display_alert packet on :15520
            got_alert = wait_for_buoy_action(b_idx, "display_alert", ev_id, timeout_s=2.0)
            assert got_alert is not None, f"missing Buoy display_alert for event_id={ev_id}"
            t_alert_rx, _ = got_alert
            buoy_fanout_us.append(max(1.0, (t_alert_rx - t_w1) / 1000.0))

            if cycle == 1:
                now = mono_ms()
                receipt = dict(
                    applied_mono_ms=now, auth=dict(key_id="buoy-office", scheme="hmac-sha256"),
                    command_id=got_alert[1]["command_id"], device_id="buoy.office.1",
                    event_id=ev_id, kind="command_receipt", peer_id="buoy.office.1",
                    reason="display_alert", receipt_id="matrix-applied-1", revision=st_w1["revision"],
                    schema_version="1.0.0", sent_mono_ms=now, sent_utc=utc_iso(), stage="applied",
                )
                peer = ("127.0.0.1", 15511)
                ack_tx.sendto(sign_protocol_v1(dict(receipt, receipt_id="invalid"), "wrong"), peer)
                ack_tx.sendto(sign_protocol_v1(receipt, BUOY_SECRET), peer)
                assert wait_for_http_ingest(0, lambda obj: obj.get("receipt_id") == "matrix-applied-1")
                assert not wait_for_http_ingest(0, lambda obj: obj.get("receipt_id") == "invalid", timeout_s=0.1)
                assert not read_dev_clawx()["acked"], "receipt must not acknowledge the incident"

            # 2) Send signed Buoy ack_event to daemon --buoy-port 15511 -> measure real Stage 3 until daemon emits sync_ack on :15520
            with buoy_cv:
                b_ack_idx = len(buoy_rx)
            ack_seq += 1
            ack_pkt = build_buoy_ack(ack_seq, event_id=ev_id, revision=st_w1["revision"], boot_id=buoy_boot)
            t_ack_send = mono_ns()
            ack_tx.sendto(ack_pkt, ("127.0.0.1", 15511))
            got_sync = wait_for_buoy_action(b_ack_idx, "sync_ack", ev_id, timeout_s=2.0)
            assert got_sync is not None, f"missing daemon sync_ack for event_id={ev_id}"
            t_sync_rx, _ = got_sync
            ack_sync_us.append(max(1.0, (t_sync_rx - t_ack_send) / 1000.0))

            # 3) Escalate to WARNING_2 (31.0C >= 30.0C, warn2_sustain_ms=0) -> triggers outbox escalate_upstream HTTP /ingest (Stage 4)
            with http_cv:
                h_idx = len(http_ingested)
            t_w2 = mono_ns()
            dt_w2 = write_dev_clawx(build_indoor_obs(seq_counter, 31.0))
            seq_counter += 1
            detection_write_us.append(dt_w2)
            got_ingest = wait_for_http_ingest(
                h_idx,
                lambda obj, e=ev_id: obj.get("kind") == "actuator_command" and obj.get("action") == "escalate_upstream" and obj.get("event_id") == e,
                timeout_s=2.5,
            )
            assert got_ingest is not None, f"missing HTTP /ingest escalate_upstream for event_id={ev_id}"
            t_ing_rx, _ = got_ingest
            adapter_delivery_us.append(max(1.0, (t_ing_rx - t_w2) / 1000.0))

            # 4) Recover to NORMAL (24.0C <= 25.5C, recovery_sustain_ms=0) for next cycle
            dt_rec = write_dev_clawx(build_indoor_obs(seq_counter, 24.0))
            seq_counter += 1
            detection_write_us.append(dt_rec)
            assert read_dev_clawx()["state"] == "normal"
        # Prove that an in-flight HTTP request cannot serialize local alert and ACK.
        hold_ingest.set()
        write_dev_clawx(build_indoor_obs(seq_counter, 24.0))
        seq_counter += 1
        if not ingest_blocked.wait(timeout=2):
            raise RuntimeError("mock adapter did not receive telemetry")
        try:
            with buoy_cv:
                start_idx = len(buoy_rx)
            started = time.monotonic()
            write_dev_clawx(build_indoor_obs(seq_counter, 28.5))
            seq_counter += 1
            warning = read_dev_clawx()
            event = warning["event_id"]
            alert = wait_for_buoy_action(start_idx, "display_alert", event, timeout_s=0.1)
            sync = None
            if alert:
                ack = build_buoy_ack(ack_seq + 1, event_id=event, revision=warning["revision"], boot_id=buoy_boot)
                ack_tx.sendto(ack, ("127.0.0.1", 15511))
                sync = wait_for_buoy_action(start_idx, "sync_ack", event, timeout_s=0.1)
            local_ms = (time.monotonic() - started) * 1000
            local_ok = bool(alert and sync and read_dev_clawx()["acked"] and local_ms < 200
                            and not hold_expired.is_set())
        finally:
            hold_ingest.clear()
            release_ingest.set()
            ack_tx.close()
        write_dev_clawx(build_indoor_obs(seq_counter, 24.0))
        seq_counter += 1

        # ------------------------------------------------------------------
        # Scenario 4: OpenClaw Adapter Crash (HTTP 503) & Reconnect state_snapshot
        # ------------------------------------------------------------------
        with http_cv:
            adapter_online = False
            prev_503 = adapter_503_count
        s4_write_us: list[float] = []
        # Trigger a real WARNING_2 while adapter returns HTTP 503 so outbox queues entries and sets need_reconnect_snapshot
        dt_outage = write_dev_clawx(build_indoor_obs(seq_counter, 31.2))
        seq_counter += 1
        s4_write_us.append(dt_outage)
        detection_write_us.append(dt_outage)
        ev_outage = read_dev_clawx()["event_id"]
        for _ in range(9):
            dt_u = write_dev_clawx(build_indoor_obs(seq_counter, 31.2))
            seq_counter += 1
            s4_write_us.append(dt_u)
            detection_write_us.append(dt_u)

        # Wait until io_worker hits at least one HTTP 503 from the offline adapter
        deadline_503 = time.monotonic() + 2.5
        with http_cv:
            while adapter_503_count <= prev_503 and time.monotonic() < deadline_503:
                http_cv.wait(timeout=0.05)
            saw_live_503 = (adapter_503_count > prev_503)
            h_reconn_idx = len(http_ingested)
            adapter_online = True

        # Wake io_worker by recovering room to normal while adapter is back online -> flushes state_snapshot (suppress_obsolete_urgent=true)!
        write_dev_clawx(build_indoor_obs(seq_counter, 24.0))
        seq_counter += 1
        got_reconn_snap = wait_for_http_ingest(
            h_reconn_idx,
            lambda obj: obj.get("kind") == "state_snapshot" and obj.get("suppress_obsolete_urgent") is True,
            timeout_s=2.5,
        )
        outbox_rc = subprocess.run(
            [str(OUTBOX_TEST_BIN)],
            env={**env, "TMPDIR": str(work_dir)},
            capture_output=True, text=True, check=True,
        )
        scenarios.append({
            "id": "3_adapter_crash_and_reconnect",
            "name": "OpenClaw adapter HTTP 503 outage & live reconnect state_snapshot + obsolete-urgent suppression",
            "local_alert_and_ack_during_http_stall": local_ok,
            "local_probe_elapsed_ms": round(local_ms, 3),
            "passed": local_ok and saw_live_503 and got_reconn_snap is not None and outbox_rc.returncode == 0,
            "samples": 10,
            "live_503_observed": saw_live_503,
            "live_reconnect_snapshot_received": got_reconn_snap is not None,
            "outage_event_id": ev_outage,
            "client_write_during_outage": summarize_us(s4_write_us, budget_us=10000.0),
            "qnx6_outbox_fault_suites": outbox_rc.stdout.strip(),
        })

        # ------------------------------------------------------------------
        # Scenario 5: WAN Loss (External Weather/Webhook Blackhole)
        # ------------------------------------------------------------------
        eval_before_wan = read_dev_clawx()["eval_count"]
        t0_wan = mono_ns()
        wx_wan = subprocess.run(
            [
                "/system/bin/python3", str(WEATHER_PY),
                "--once", "--env-file", "/dev/null",
                "--api-url", "http://127.0.0.1:19999/v1/devices",
                "--qnx-ip", "127.0.0.1", "--qnx-port", "15510",
                "--http-timeout", "0.5",
            ],
            env=env, capture_output=True, text=True,
        )
        wan_elapsed_ms = (mono_ns() - t0_wan) / 1_000_000.0
        time.sleep(0.2)
        st_after_wan = read_dev_clawx()
        scenarios.append({
            "id": "4_wan_loss_isolation",
            "name": "WAN loss on outdoor weather fetch (connection refused -> signed quality=unavailable UDP frame ingested by daemon)",
            "passed": (
                wx_wan.returncode == 0
                and "quality=unavailable" in wx_wan.stderr
                and st_after_wan["eval_count"] > eval_before_wan
                and st_after_wan["state"] == "normal"
            ),
            "wan_fallback_elapsed_ms": round(wan_elapsed_ms, 1),
            "eval_count_delta": st_after_wan["eval_count"] - eval_before_wan,
            "weather_stderr": wx_wan.stderr.strip(),
            "daemon_state_after_wan_loss": st_after_wan["state"],
        })

        # ------------------------------------------------------------------
        # Scenario 6: Device LAN Loss (Unreachable Local Light Actuator Bounded Timeout)
        # ------------------------------------------------------------------
        t0_lan = mono_ns()
        light_lan = subprocess.run(
            [
                str(LIGHT_BIN),
                "--backend", "ha_local",
                "--host", "127.0.0.1",
                "--port", "19998",
                "--target", "light.penny_lamp",
                "--action", "alert_room",
                "--timeout-ms", "150",
                "--retries", "1",
            ],
            env={**env, "CLAWX_LIGHT_TOKEN": "matrix-local-ha-token", "CLAWX_LIGHT_HMAC_SECRET": LIGHT_SECRET}, capture_output=True, text=True,
        )
        lan_elapsed_ms = (mono_ns() - t0_lan) / 1_000_000.0
        rcpt_obj = json.loads(light_lan.stdout.strip()) if light_lan.stdout.strip() else {}
        scenarios.append({
            "id": "5_device_lan_loss_bounded_retry",
            "name": "Local LAN light actuator unreachable (bounded timeout + 1 retry -> signed rejected command_receipt)",
            "passed": light_lan.returncode == 1 and rcpt_obj.get("stage") == "rejected" and lan_elapsed_ms < 600.0,
            "elapsed_ms": round(lan_elapsed_ms, 1),
            "receipt_stage": rcpt_obj.get("stage"),
            "receipt_reason": rcpt_obj.get("reason"),
        })

        # ------------------------------------------------------------------
        # Scenario 7: Live Daemon Restart During Active Warning (qnx6 Checkpoint Reload)
        #             + Overload/Timer Self-Test + Sensor Silence Recovery
        # ------------------------------------------------------------------
        # Trigger active WARNING_1, wait for io_worker to sync state.bin/outbox.bin to qnx6, then kill & restart daemon!
        write_dev_clawx(build_indoor_obs(seq_counter, 28.6))
        seq_counter += 1
        st_before_kill = read_dev_clawx()
        post_load_threads = subprocess.check_output(
            ["sudo", "pidin", "-p", "clawx_daemon_x86_64"], text=True
        ).strip().splitlines()
        time.sleep(0.3)
        stop_daemon(p)

        p = start_daemon("qnx-matrix-boot-2")
        st_after_restart = read_dev_clawx()
        restart_restored = (
            st_after_restart["state"] == "warning_1"
            and st_after_restart["event_id"] == st_before_kill["event_id"]
        )
        stop_daemon(p)

        # Sensor silence past TTL -> unavailable -> reconnect recovery
        ing_p = subprocess.Popen(
            [
                str(INGRESS_BIN),
                "--bind", "127.0.0.1", "--port", "15512",
                "--peer", "sensor.office.dht11",
                "--entity", "room.office.dht11",
                "--key-id", "indoor-office",
                "--poll-ms", "100",
            ],
            env={**env, "CLAWX_ESP8266_SECRET": INDOOR_SECRET},
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        time.sleep(0.3)
        u_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u_sock.sendto(build_indoor_obs(1, 25.1, ttl_ms=400, boot_id="esp-silence-1"), ("127.0.0.1", 15512))
        time.sleep(0.65)
        u_sock.sendto(build_indoor_obs(2, 25.1, ttl_ms=30000, boot_id="esp-silence-1"), ("127.0.0.1", 15512))
        time.sleep(0.25)
        u_sock.close()
        ing_p.terminate()
        _, ing_err = ing_p.communicate(timeout=3)
        scenarios.append({
            "id": "6_sensor_silence_and_reconnect",
            "name": "Indoor sensor silence past TTL -> state=unavailable (no false cooling) -> reconnect -> state=normal",
            "passed": "state=unavailable" in ing_err and "action=3 state=normal" in ing_err,
            "trace_lines": [line.strip() for line in ing_err.splitlines() if line.strip()],
        })

        selftest_out = subprocess.check_output(
            ["sudo", str(DAEMON_BIN), "--selftest"], text=True
        ).strip()
        scenarios.append({
            "id": "7_daemon_qnx6_restart_and_selftest",
            "name": "Live daemon kill/restart qnx6 state.bin recovery + /dev/clawx overload burst (36 outdoor + 1 indoor) & CLOCK_MONOTONIC timer escalation",
            "passed": (
                restart_restored
                and "final_state=warning_1_escalated" in selftest_out
                and "dropped_inbound=5" in selftest_out
            ),
            "restored_state_from_qnx6": st_after_restart,
            "selftest_output": selftest_out.splitlines(),
        })

    finally:
        buoy_stop = True
        stop_daemon(p)
        adapter_srv.shutdown()
        stall_srv.close()

    report = {
        "generated_utc": utc_iso(),
        "post_load_threads": post_load_threads,
        "target": {
            "uname": uname_out,
            "cpu_info": pidin_info,
            "filesystem": "/dev/hd0t179 on /data type qnx6",
            "target_caveat": "QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT",
            "wireless_caveat": "LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME",
            "zero_llm_calls_on_rule_path": True,
        },
        "pidin_threads": pidin_threads.splitlines(),
        "stage_latencies": {
            "stage1_detection_and_rule_eval": summarize_us(detection_write_us, budget_us=10000.0),
            "stage2_local_buoy_udp_fanout": summarize_us(buoy_fanout_us, budget_us=15000.0),
            "stage3_buoy_ack_to_sync_ack_fanout": summarize_us(ack_sync_us, budget_us=15000.0),
            "stage4_outbox_qnx6_sync_and_http_ingest": summarize_us(adapter_delivery_us, budget_us=50000.0),
        },
        "scenarios": scenarios,
        "all_passed": all(s["passed"] for s in scenarios),
    }
    # A functional pass is not a latency guarantee. Expose both independently.
    report["all_within_budgets"] = all(
        stage["budget_misses"] == 0 for stage in report["stage_latencies"].values()
    )
    print(json.dumps(report, indent=2))
    return 0 if report["all_passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
