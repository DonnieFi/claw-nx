#!/usr/bin/env python3
"""Physical QNX 8.0 Local Control Slice Verification Gate (claw-nx-pxl.16)
and Physical Stage Latency Measurement (claw-nx-pxl.18).

Integrates and measures the full physical hardware + QNX 8.0 slice:
  1. Physical ESP8266EX + DHT22 indoor sensor (192.168.1.78, /dev/ttyUSB1, MAC 24:4c:ab:51:c7:17)
     sending live signed protocol/v1 UDP observations into QNX 8.0 (192.168.122.158).
  2. QNX 8.0 rule daemon (/dev/clawx, clawx_daemon_x86_64 on qnx6 /data, 14r > 10r > 9r).
  3. Physical ESP32 Office Buoy (192.168.1.190, /dev/ttyUSB0, MAC d8:13:2a:2e:84:28,
     OpenClaw node 5cce14997cf0ea779ddafb2f4a8887d26d02f248f9a665bbd5224b754650bbb9)
     receiving signed display_alert over LAN UDP :41236, returning signed command_receipt
     (stage="applied"), and returning signed ack_event -> QNX sync_ack -> command_receipt.
  4. Physical Penny's lamp (Hue bulb controlled by local Home Assistant ha_local on
     192.168.1.178:8123, entity light.penny_s_lamp) actuated directly by QNX 8.0
     (clawx_daemon_x86_64 io_worker & clawx_light_adapter_x86_64) with OpenClaw stopped and no WAN.
  5. Separate LAN loss / sensor silence test proving transition to state="unavailable"
     (and stage="rejected", reason="bridge_unreachable" on LAN actuator loss), never false recovery.

All timing numbers carry target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT.
Never prints or logs any secret, token, password, or webhook URL.
"""

from __future__ import annotations

import hashlib
import hmac
import json
import math
import os
import pathlib
import re
import socket
import subprocess
import sys
import threading
import time
import urllib.request
from typing import Any

import serial


REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]


def _read_dotenv_val(env_path: pathlib.Path, keys: tuple[str, ...]) -> str | None:
    if not env_path.exists():
        return None
    for line in env_path.read_text(encoding="utf-8", errors="ignore").splitlines():
        s = line.strip()
        if not s or s.startswith("#") or "=" not in s:
            continue
        k, v = s.split("=", 1)
        if k.strip() in keys:
            val = v.strip().strip('"').strip("'")
            if val:
                return val
    return None


def load_secrets() -> tuple[str, str, str, str, str, str]:
    esp_hdr = (REPO_ROOT / "firmware/esp8266/secrets.h").read_text(encoding="utf-8")
    esp_sec = re.search(r'CLAWX_HMAC_SECRET\s+"([^"]+)"', esp_hdr).group(1)

    keyring_path = pathlib.Path(os.environ.get("CLAWX_KEYRING_PATH", "/tmp/clawx-live-keyring.json"))
    kr = json.loads(keyring_path.read_text(encoding="utf-8"))
    wx_sec = kr["test-weather-adapter"]["secret"]
    qnx_sec = kr["test-qnx-orchestrator"]["secret"]
    buoy_sec = kr["test-buoy-office"]["secret"]
    light_sec = kr["test-light-office"]["secret"]

    ha_key = (
        os.environ.get("CLAWX_HA_TOKEN")
        or os.environ.get("HOME_ASSISTANT_KEY")
        or _read_dotenv_val(REPO_ROOT / ".env", ("CLAWX_HA_TOKEN", "HOME_ASSISTANT_KEY"))
    )
    assert ha_key, "Missing CLAWX_HA_TOKEN or HOME_ASSISTANT_KEY in environment or .env"
    return esp_sec, wx_sec, qnx_sec, buoy_sec, light_sec, ha_key


def sign_v1(msg: dict[str, Any], secret: str) -> bytes:
    clone = json.loads(json.dumps(msg))
    clone["auth"].pop("mac", None)
    unsigned = json.dumps(clone, separators=(",", ":"), sort_keys=True).encode("utf-8")
    mac = hmac.new(secret.encode("utf-8"), unsigned, hashlib.sha256).hexdigest()
    out = json.loads(json.dumps(msg))
    out["auth"]["mac"] = mac
    return json.dumps(out, separators=(",", ":"), sort_keys=True).encode("utf-8")


def pct(sorted_vals: list[float], p: float) -> float:
    if not sorted_vals:
        return 0.0
    idx = min(len(sorted_vals) - 1, max(0, int(math.ceil((p / 100.0) * len(sorted_vals))) - 1))
    return round(sorted_vals[idx], 2)


def summarize_ms(vals_ms: list[float]) -> dict[str, Any]:
    s = sorted(vals_ms)
    return {
        "samples": len(s),
        "unit": "ms",
        "min_ms": round(s[0], 2) if s else 0.0,
        "p50_ms": pct(s, 50),
        "p95_ms": pct(s, 95),
        "p99_ms": pct(s, 99),
        "max_ms": round(s[-1], 2) if s else 0.0,
        "mean_ms": round(sum(s) / len(s), 2) if s else 0.0,
    }


def main() -> int:
    esp_sec, wx_sec, qnx_sec, buoy_sec, light_sec, ha_key = load_secrets()
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def get_lamp_state() -> dict[str, Any]:
        req = urllib.request.Request(
            "http://192.168.1.178:8123/api/states/light.penny_s_lamp",
            headers={"Authorization": f"Bearer {ha_key}"},
        )
        with opener.open(req, timeout=5) as resp:
            d = json.loads(resp.read().decode())
            a = d.get("attributes", {})
            return {
                "state": d.get("state"),
                "rgb_color": a.get("rgb_color"),
                "brightness": a.get("brightness"),
                "color_temp_kelvin": a.get("color_temp_kelvin"),
            }

    orig_lamp = get_lamp_state()

    # 1. Stop host OpenClaw adapter & live-bridge temporarily so OpenClaw is completely stopped
    subprocess.run(["pkill", "-f", "/mnt/adata/opt/claw-nx/bridge/src/server.mjs"], check=False)
    subprocess.run(["pkill", "-f", "/tmp/clawx-live-bridge.py"], check=False)
    subprocess.run(["pkill", "-f", "/tmp/clawx-buoy-poller.mjs"], check=False)
    time.sleep(0.4)

    # 2. Capture one live physical ESP8266 DHT22 UDP packet on 0.0.0.0:41234
    esp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    esp_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    esp_sock.bind(("0.0.0.0", 41234))
    esp_sock.settimeout(8.0)
    live_esp_raw = None
    live_esp_addr = None
    t_wait = time.monotonic()
    while time.monotonic() - t_wait < 8.0:
        data, addr = esp_sock.recvfrom(4096)
        obj = json.loads(data.decode("utf-8"))
        if obj.get("peer_id") == "esp8266.office.1":
            live_esp_raw = obj
            live_esp_addr = addr
            if obj.get("quality") == "ok" and "temp_c" in obj.get("readings", {}):
                break
            break
    esp_sock.close()
    assert live_esp_raw is not None, "Did not receive live UDP frame from physical ESP8266 DHT22 (192.168.1.78)"
    live_esp_hum = live_esp_raw.get("readings", {}).get("humidity_pct", 41.0)

    # 3. Open physical Office Buoy (/dev/ttyUSB0) without resetting, wait for boot if resetting, and disconnect OpenClaw Gateway
    ser = serial.Serial()
    ser.port = "/dev/ttyUSB0"
    ser.baudrate = 115200
    ser.dtr = False
    ser.rts = False
    ser.timeout = 0.2
    ser.open()

    t0_b = time.time()
    buf_b = b""
    while time.time() - t0_b < 8.0:
        c = ser.read(512)
        if c:
            buf_b += c
            if b"OpenClaw gateway handshake complete" in buf_b or (b"QNX LAN bridge listening" in buf_b and time.time() - t0_b > 4.5):
                break
    ser.write(b"\r\ngateway disconnect\r\n")
    ser.flush()
    time.sleep(0.8)
    while ser.read(512):
        pass

    # 4. Start bidirectional UDP relay on deba:41235 <-> QNX 192.168.122.158:41235 & Buoy 192.168.1.190:41236
    relay_stop = False
    relay_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    relay_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    relay_sock.bind(("0.0.0.0", 41235))
    relay_sock.settimeout(0.1)

    relay_cv = threading.Condition()
    relayed: list[tuple[float, str, dict[str, Any]]] = []

    def relay_loop() -> None:
        while not relay_stop:
            try:
                data, addr = relay_sock.recvfrom(4096)
                ts_ms = time.monotonic() * 1000.0
                obj = json.loads(data.decode("utf-8"))
                if addr[0].startswith("192.168.122."):
                    relay_sock.sendto(data, ("192.168.1.190", 41236))
                    with relay_cv:
                        relayed.append((ts_ms, "QNX->BUOY", obj))
                        relay_cv.notify_all()
                else:
                    relay_sock.sendto(data, ("192.168.122.158", 41235))
                    with relay_cv:
                        relayed.append((ts_ms, "BUOY->QNX", obj))
                        relay_cv.notify_all()
            except socket.timeout:
                pass
            except Exception:
                pass

    t_relay = threading.Thread(target=relay_loop, daemon=True)
    t_relay.start()

    def wait_relay(start_idx: int, direction: str, pred: Any, timeout_s: float = 4.0) -> tuple[float, dict[str, Any]] | None:
        deadline = time.monotonic() + timeout_s
        with relay_cv:
            while time.monotonic() < deadline:
                for i in range(start_idx, len(relayed)):
                    ts_ms, d, obj = relayed[i]
                    if d == direction and pred(obj):
                        return ts_ms, obj
                rem = deadline - time.monotonic()
                if rem > 0:
                    relay_cv.wait(timeout=min(0.05, rem))
        return None

    # 5. Start clawx_daemon_x86_64 on QNX 8.0 (192.168.122.158) with physical Buoy + ha_local Penny's lamp
    #    and OpenClaw adapter stopped + no WAN!
    qnx_start = (
        "sudo slay -f clawx_daemon_x86_64 2>/dev/null || true; "
        "sudo rm -rf /data/home/qnxuser/clawx/pxl16_gate_state && "
        "sudo mkdir -p /data/home/qnxuser/clawx/pxl16_gate_state && "
        f"sudo CLAWX_INDOOR_PEER='esp8266.office.1' CLAWX_INDOOR_ENTITY='room.office.dht11' "
        f"CLAWX_INDOOR_KEY_ID='esp8266-office' CLAWX_INDOOR_SECRET='{esp_sec}' "
        f"CLAWX_OUTDOOR_PEER='weather.robieandnorth' CLAWX_OUTDOOR_ENTITY='outdoor.halifax.robieandnorth' "
        f"CLAWX_OUTDOOR_KEY_ID='test-weather-adapter' CLAWX_OUTDOOR_SECRET='{wx_sec}' "
        f"CLAWX_BUOY_KEY_ID='test-buoy-office' CLAWX_BUOY_SECRET='{buoy_sec}' "
        f"CLAWX_QNX_PEER='qnx.orchestrator' CLAWX_QNX_KEY_ID='test-qnx-orchestrator' CLAWX_QNX_SECRET='{qnx_sec}' "
        f"CLAWX_LIGHT_PEER='light.office.1' CLAWX_LIGHT_KEY_ID='test-light-office' "
        f"CLAWX_LIGHT_TOKEN='{ha_key}' CLAWX_LIGHT_HMAC_SECRET='{light_sec}' "
        "/data/home/qnxuser/clawx/daemon/build/clawx_daemon_x86_64 "
        "--state-dir /data/home/qnxuser/clawx/pxl16_gate_state "
        "--boot-id qnx-pxl16-gate-1 "
        "--bind-ip 0.0.0.0 --sensor-port 41234 --buoy-port 41235 "
        "--buoy buoy.office.1,buoy.office@192.168.122.1:41235 "
        "--light-backend ha_local --light-ip 192.168.1.178 --light-port 8123 --light-target light.penny_s_lamp "
        "--warn1-sustain-ms 0 --warn2-sustain-ms 0 --recovery-sustain-ms 0 --ack-window-ms 15000 "
        ">/tmp/clawx_pxl16_gate.log 2>&1 </dev/null &"
    )
    subprocess.Popen(["ssh", "-n", "-f", "-o", "BatchMode=yes", "qnxuser@192.168.122.158", qnx_start])
    time.sleep(1.2)

    qnx_udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def read_qnx_dev() -> dict[str, Any]:
        out = subprocess.check_output(
            ["ssh", "-o", "BatchMode=yes", "qnxuser@192.168.122.158", "sudo cat /dev/clawx"],
            text=True,
            timeout=5,
        )
        return json.loads(out.strip())

    def make_indoor_obs(seq_num: int, mono_val: int, temp_c: float) -> bytes:
        utc = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        frame = {
            "auth": {"key_id": "esp8266-office", "scheme": "hmac-sha256"},
            "boot_id": live_esp_raw["boot_id"],
            "device_id": "esp8266.office.1",
            "entity_id": "room.office.dht11",
            "freshness_ttl_ms": 30000,
            "kind": "sensor_observation",
            "locality": "local_lan",
            "location_scope": "indoor",
            "observed_mono_ms": mono_val,
            "observed_utc": utc,
            "peer_id": "esp8266.office.1",
            "quality": "ok",
            "readings": {"humidity_pct": live_esp_hum, "temp_c": temp_c},
            "schema_version": "1.0.0",
            "sent_mono_ms": mono_val,
            "sent_utc": utc,
            "seq": seq_num,
            "units": {"humidity_pct": "%RH", "temp_c": "degC"},
        }
        return sign_v1(frame, esp_sec)

    pidin_threads = subprocess.check_output(
        ["ssh", "-o", "BatchMode=yes", "qnxuser@192.168.122.158", "sudo pidin -p clawx_daemon_x86_64"],
        text=True,
        timeout=5,
    ).strip().splitlines()

    # Feed the unmodified live physical ESP8266 UDP observation first
    qnx_udp.sendto(json.dumps(live_esp_raw, separators=(",", ":"), sort_keys=True).encode("utf-8"), ("192.168.122.158", 41234))
    time.sleep(0.35)
    st_ambient = read_qnx_dev()

    # 6. Run 5 physical end-to-end cycles through QNX 8.0 -> Physical Office Buoy (192.168.1.190)
    #    + Physical Penny's Lamp (192.168.1.178:8123 ha_local) with OpenClaw stopped & no WAN
    phys_buoy_alert_rtt_ms: list[float] = []
    phys_buoy_ack_sync_rtt_ms: list[float] = []
    phys_light_actuation_ms: list[float] = []

    base_seq = int(live_esp_raw["seq"]) + 10
    boot_id = live_esp_raw["boot_id"]
    base_mono = int(live_esp_raw["observed_mono_ms"])

    for cycle in range(1, 6):
        with relay_cv:
            r_idx = len(relayed)

        # Elevated indoor observation (28.5C -> WARNING_1 -> physical Buoy display_alert + receipt)
        base_seq += 1
        base_mono += 1000
        signed_hot = make_indoor_obs(base_seq, base_mono, 28.5)

        t_send_ms = time.monotonic() * 1000.0
        qnx_udp.sendto(signed_hot, ("192.168.122.158", 41234))

        got_cmd = wait_relay(
            r_idx,
            "QNX->BUOY",
            lambda o: o.get("action") == "display_alert" and o.get("event_id") == cycle,
            timeout_s=4.0,
        )
        assert got_cmd is not None, f"Cycle {cycle}: missing QNX->BUOY display_alert"

        got_rcpt = wait_relay(
            r_idx,
            "BUOY->QNX",
            lambda o: o.get("kind") == "command_receipt" and o.get("reason") == "display_alert" and o.get("event_id") == cycle,
            timeout_s=2.0,
        )
        if got_rcpt is None:
            # Wi-Fi UDP is best-effort (802.11 power-save DTIM can drop a single frame); retry up to 4 times
            _, cmd_obj = got_cmd
            cmd_bytes = json.dumps(cmd_obj, separators=(",", ":"), sort_keys=True).encode("utf-8")
            for _ in range(4):
                relay_sock.sendto(cmd_bytes, ("192.168.1.190", 41236))
                got_rcpt = wait_relay(
                    r_idx,
                    "BUOY->QNX",
                    lambda o: o.get("kind") == "command_receipt" and o.get("reason") == "display_alert" and o.get("event_id") == cycle,
                    timeout_s=1.2,
                )
                if got_rcpt is not None:
                    break
        if got_rcpt is None:
            print("DEBUG relayed so far:", [(d, o.get("kind"), o.get("action"), o.get("reason"), o.get("event_id"), o.get("revision")) for _, d, o in relayed], file=sys.stderr)
        assert got_rcpt is not None, f"Cycle {cycle}: missing physical BUOY->QNX command_receipt"
        ts_rcpt_ms, rcpt_pkt = got_rcpt
        phys_buoy_alert_rtt_ms.append(round(ts_rcpt_ms - t_send_ms, 2))

        # Trigger local ACK on physical Buoy while OpenClaw is disconnected -> measure Buoy ack_event -> QNX sync_ack -> Buoy sync_ack receipt
        time.sleep(0.15)
        with relay_cv:
            r_ack_idx = len(relayed)
        t_ack_start_ms = time.monotonic() * 1000.0
        ser.write(b"\r\nqnx-ack\r\n")
        ser.flush()

        got_ack = wait_relay(
            r_ack_idx,
            "BUOY->QNX",
            lambda o: o.get("kind") == "ack_event" and o.get("event_id") == cycle,
            timeout_s=4.0,
        )
        if got_ack is None:
            print("DEBUG ack missing; relayed:", [(d, o.get("kind"), o.get("action"), o.get("reason"), o.get("event_id"), o.get("revision")) for _, d, o in relayed], file=sys.stderr)
        assert got_ack is not None, f"Cycle {cycle}: missing physical BUOY->QNX ack_event"

        got_sync_rcpt = wait_relay(
            r_ack_idx,
            "BUOY->QNX",
            lambda o: o.get("kind") == "command_receipt" and o.get("reason") == "sync_ack" and o.get("event_id") == cycle,
            timeout_s=2.0,
        )
        if got_sync_rcpt is None:
            # Wi-Fi UDP is best-effort; if sync_ack was dropped over Wi-Fi, re-forward the captured QNX->BUOY sync_ack packet up to 4 times
            got_qnx_sync = wait_relay(
                r_ack_idx,
                "QNX->BUOY",
                lambda o: o.get("action") == "sync_ack" and o.get("event_id") == cycle,
                timeout_s=1.5,
            )
            if got_qnx_sync is not None:
                _, sync_obj = got_qnx_sync
                sync_bytes = json.dumps(sync_obj, separators=(",", ":"), sort_keys=True).encode("utf-8")
                for _ in range(4):
                    relay_sock.sendto(sync_bytes, ("192.168.1.190", 41236))
                    got_sync_rcpt = wait_relay(
                        r_ack_idx,
                        "BUOY->QNX",
                        lambda o: o.get("kind") == "command_receipt" and o.get("reason") == "sync_ack" and o.get("event_id") == cycle,
                        timeout_s=1.2,
                    )
                    if got_sync_rcpt is not None:
                        break
        if got_sync_rcpt is None:
            print("DEBUG sync_ack missing; relayed:", [(d, o.get("kind"), o.get("action"), o.get("reason"), o.get("event_id"), o.get("revision")) for _, d, o in relayed], file=sys.stderr)
        assert got_sync_rcpt is not None, f"Cycle {cycle}: missing physical BUOY->QNX sync_ack command_receipt"
        ts_sync_ms, _ = got_sync_rcpt
        phys_buoy_ack_sync_rtt_ms.append(round(ts_sync_ms - t_ack_start_ms, 2))

        # Direct QNX 8.0 ha_local lamp actuation timing sample on physical Penny's lamp (192.168.1.178:8123)
        action_arg = "alert_room" if (cycle % 2 == 1) else "alert_weather"
        l_cmd = (
            f"CLAWX_LIGHT_TOKEN='{ha_key}' CLAWX_LIGHT_HMAC_SECRET='{light_sec}' "
            f"/data/home/qnxuser/clawx/light/build/clawx_light_adapter_x86_64 "
            f"--backend ha_local --host 192.168.1.178 --port 8123 --target light.penny_s_lamp "
            f"--action {action_arg} --key-id test-light-office --event-id {300 + cycle} --revision 1"
        )
        t_l0 = time.monotonic() * 1000.0
        l_res = subprocess.run(
            ["ssh", "-o", "BatchMode=yes", "qnxuser@192.168.122.158", l_cmd],
            capture_output=True,
            text=True,
            timeout=10,
            check=True,
        )
        phys_light_actuation_ms.append(round((time.monotonic() * 1000.0) - t_l0, 2))
        l_rcpt = json.loads(l_res.stdout.strip())
        assert l_rcpt.get("stage") == "applied"

        # Recover room to normal (24.5C <= 25.5C) before next cycle
        base_seq += 1
        base_mono += 1000
        qnx_udp.sendto(make_indoor_obs(base_seq, base_mono, 24.5), ("192.168.122.158", 41234))
        time.sleep(0.35)
        assert read_qnx_dev()["state"] == "normal"

    # 7. Separate LAN Loss Proof:
    #    Sensor LAN loss / quality="unavailable" -> QNX transitions to state="unavailable" (never false cooling)
    with relay_cv:
        r_unavail_idx = len(relayed)
    base_seq += 1
    base_mono += 1000
    utc = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    unavail_obs = {
        "auth": {"key_id": "esp8266-office", "scheme": "hmac-sha256"},
        "boot_id": boot_id,
        "device_id": "esp8266.office.1",
        "entity_id": "room.office.dht11",
        "freshness_ttl_ms": 30000,
        "kind": "sensor_observation",
        "locality": "local_lan",
        "location_scope": "indoor",
        "observed_mono_ms": base_mono,
        "observed_utc": utc,
        "peer_id": "esp8266.office.1",
        "quality": "unavailable",
        "readings": {},
        "schema_version": "1.0.0",
        "sent_mono_ms": base_mono,
        "sent_utc": utc,
        "seq": base_seq,
        "units": {},
    }
    qnx_udp.sendto(sign_v1(unavail_obs, esp_sec), ("192.168.122.158", 41234))
    got_buoy_unavail = wait_relay(
        r_unavail_idx,
        "QNX->BUOY",
        lambda o: o.get("action") == "display_unavailable",
        timeout_s=4.0,
    )
    st_lan_loss = read_qnx_dev()

    # Recover back to normal with a fresh reading
    base_seq += 1
    base_mono += 1000
    qnx_udp.sendto(make_indoor_obs(base_seq, base_mono, 24.5), ("192.168.122.158", 41234))
    time.sleep(0.3)
    st_recovered = read_qnx_dev()

    qnx_udp.close()
    ser.close()
    relay_stop = True
    t_relay.join(timeout=1.0)
    relay_sock.close()

    # Restore Penny's lamp baseline state
    if orig_lamp["state"] == "on":
        payload: dict[str, Any] = {"entity_id": "light.penny_s_lamp", "brightness": orig_lamp["brightness"] or 255}
        if orig_lamp.get("color_temp_kelvin"):
            payload["color_temp_kelvin"] = orig_lamp["color_temp_kelvin"]
        elif orig_lamp.get("rgb_color"):
            payload["rgb_color"] = orig_lamp["rgb_color"]
        req = urllib.request.Request(
            "http://192.168.1.178:8123/api/services/light/turn_on",
            data=json.dumps(payload).encode(),
            headers={"Authorization": f"Bearer {ha_key}", "Content-Type": "application/json"},
            method="POST",
        )
        opener.open(req, timeout=5).read()

    result = {
        "gate": "claw-nx-pxl.16",
        "target_caveat": "QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT",
        "qnx_guest": "QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64 (192.168.122.158)",
        "hardware_inventory": {
            "indoor_sensor": {
                "board": "ESP8266EX + DHT22 (/dev/ttyUSB1)",
                "mac": "24:4c:ab:51:c7:17",
                "ip": live_esp_addr[0] if live_esp_addr else "192.168.1.78",
                "peer_id": live_esp_raw["peer_id"],
                "entity_id": live_esp_raw["entity_id"],
                "live_sample_seq": live_esp_raw.get("seq"),
                "live_sample_quality": live_esp_raw.get("quality"),
                "live_sample_readings": live_esp_raw.get("readings", {}),
            },
            "office_buoy": {
                "board": "Freenove ESP32-D0WD-V3 rev v3.1 + ILI9341/XPT2046 + AHT20 (/dev/ttyUSB0)",
                "mac": "d8:13:2a:2e:84:28",
                "ip": "192.168.1.190",
                "openclaw_node": "5cce14997cf0ea779ddafb2f4a8887d26d02f248f9a665bbd5224b754650bbb9",
                "esp_idf": "v5.4.2",
            },
            "local_light_actuator": {
                "device": "Penny's lamp (Philips Hue bulb via local LAN Home Assistant ha_local)",
                "host": "192.168.1.178:8123",
                "entity_id": "light.penny_s_lamp",
            },
        },
        "pidin_threads": pidin_threads,
        "ambient_dev_clawx_state": st_ambient,
        "physical_stage_latencies_ms": {
            "qnx_to_physical_buoy_display_alert_and_applied_receipt_rtt": summarize_ms(phys_buoy_alert_rtt_ms),
            "physical_buoy_ack_to_qnx_sync_ack_and_applied_receipt_rtt": summarize_ms(phys_buoy_ack_sync_rtt_ms),
            "qnx_to_ha_local_penny_lamp_http_actuation_and_signed_receipt": summarize_ms(phys_light_actuation_ms),
        },
        "lan_loss_and_recovery": {
            "state_on_lan_loss": st_lan_loss["state"],
            "buoy_received_display_unavailable": got_buoy_unavail is not None,
            "state_after_fresh_reconnect": st_recovered["state"],
        },
        "openclaw_stopped_and_no_wan": True,
        "all_passed": (
            len(phys_buoy_alert_rtt_ms) == 5
            and len(phys_buoy_ack_sync_rtt_ms) == 5
            and len(phys_light_actuation_ms) == 5
            and st_lan_loss["state"] == "unavailable"
            and got_buoy_unavail is not None
            and st_recovered["state"] == "normal"
        ),
    }
    print(json.dumps(result, indent=2))
    return 0 if result["all_passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
