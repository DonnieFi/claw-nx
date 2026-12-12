#!/usr/bin/env python3
"""Physical QNX 8.0 Local Control Slice Verification Gate (claw-nx-pxl.16)
and Physical Stage Latency Measurement (claw-nx-pxl.18).

Historical, operator-only serial test. Requires a dedicated lab with the addresses
below and a freshly started, isolated daemon (event_id=0, no reachable adapter,
sensor/command ports 41234/41235, Buoy via host relay 192.168.122.1:41235,
zero warn1/warn2/recovery sustain and 15000 ms ACK). Run with --serial-test
only in that lab. It injects five synthetic heat cycles and serial ACKs.
The operator owns daemon startup, shutdown and any network isolation.
This cannot prove human touch, gateway outage or WAN isolation.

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
from typing import Any



REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]


def load_secrets() -> tuple[str, str, str]:
    esp_hdr = (REPO_ROOT / "firmware/esp8266/secrets.h").read_text(encoding="utf-8")
    esp_sec = re.search(r'CLAWX_HMAC_SECRET\s+"([^"]+)"', esp_hdr).group(1)

    keyring_path = pathlib.Path(os.environ["CLAWX_KEYRING_PATH"])
    kr = json.loads(keyring_path.read_text(encoding="utf-8"))
    qnx_sec = kr["test-qnx-orchestrator"]["secret"]
    buoy_sec = kr["test-buoy-office"]["secret"]
    return esp_sec, qnx_sec, buoy_sec


def valid_mac(data: bytes, secret: str) -> bool:
    # Keep the sender's decimal representation intact.
    unsigned, count = re.subn(rb',"mac":"[0-9a-f]{64}"', b"", data, count=1)
    if count != 1:
        return False
    expected = hmac.new(secret.encode(), unsigned, hashlib.sha256).hexdigest()
    return hmac.compare_digest(expected, json.loads(data).get("auth", {}).get("mac", ""))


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
    if sys.argv[1:] != ["--serial-test"] or not __debug__:
        raise SystemExit(__doc__)
    esp_sec, qnx_sec, buoy_sec = load_secrets()
    status = subprocess.check_output(
        ["ssh", "-o", "BatchMode=yes", "qnxuser@192.168.122.158", "sudo -n cat /dev/clawx"],
        timeout=5,
    )
    if json.loads(status)["event_id"] != 0:
        raise SystemExit("A fresh dedicated daemon is required")

    # 2. Capture one live physical ESP8266 DHT22 UDP packet on 0.0.0.0:41234
    esp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    esp_sock.bind(("0.0.0.0", 41234))
    esp_sock.settimeout(8.0)
    live_esp_raw = None
    live_esp_addr = None
    t_wait = time.monotonic()
    while time.monotonic() - t_wait < 8.0:
        data, addr = esp_sock.recvfrom(4096)
        obj = json.loads(data.decode("utf-8"))
        if (obj.get("peer_id") == "esp8266.office.1" and obj.get("quality") == "ok"
                and "temp_c" in obj.get("readings", {}) and valid_mac(data, esp_sec)):
            live_esp_raw = obj
            live_esp_addr = addr
            live_frame = data
            break
    esp_sock.close()
    assert live_esp_raw is not None, "Did not receive live UDP frame from physical ESP8266 DHT22 (192.168.1.78)"
    live_esp_hum = live_esp_raw.get("readings", {}).get("humidity_pct", 41.0)

    # Serial ACK injection does not require a gateway disconnect.
    import serial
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
    ser.reset_input_buffer()

    # 4. Start bidirectional UDP relay on deba:41235 <-> QNX 192.168.122.158:41235 & Buoy 192.168.1.190:41236
    relay_stop = False
    relay_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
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
                if addr[0] == "192.168.122.158" and valid_mac(data, qnx_sec):
                    relay_sock.sendto(data, ("192.168.1.190", 41236))
                    with relay_cv:
                        relayed.append((ts_ms, "QNX->BUOY", obj))
                        relay_cv.notify_all()
                elif addr[0] == "192.168.1.190" and valid_mac(data, buoy_sec):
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
    qnx_udp.sendto(live_frame, ("192.168.122.158", 41234))
    time.sleep(0.35)
    st_ambient = read_qnx_dev()

    # 6. Run 5 physical end-to-end cycles through QNX 8.0 -> Physical Office Buoy (192.168.1.190)
    phys_buoy_alert_rtt_ms: list[float] = []
    phys_buoy_ack_sync_rtt_ms: list[float] = []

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

        # Trigger local ACK on physical Buoy via the serial port -> measure Buoy ack_event -> QNX sync_ack -> Buoy sync_ack receipt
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

    result = {
        "gate": "claw-nx-pxl.16",
        "target_caveat": "QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT",
        "qnx_guest": "QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64 (192.168.122.158)",
        "hardware_inventory": {
            "indoor_sensor": {
                "board": "ESP8266EX + DHT22 (/dev/ttyUSB1)",
                "ip": live_esp_addr[0] if live_esp_addr else "192.168.1.78",
                "peer_id": live_esp_raw["peer_id"],
                "entity_id": live_esp_raw["entity_id"],
                "live_sample_seq": live_esp_raw.get("seq"),
                "live_sample_quality": live_esp_raw.get("quality"),
                "live_sample_readings": live_esp_raw.get("readings", {}),
            },
            "office_buoy": {
                "board": "Freenove ESP32-D0WD-V3 rev v3.1 + ILI9341/XPT2046 + AHT20 (/dev/ttyUSB0)",
                "ip": "192.168.1.190",
                "esp_idf": "v5.4.2",
            },
        },
        "pidin_threads": pidin_threads,
        "ambient_dev_clawx_state": st_ambient,
        "physical_stage_latencies_ms": {
            "qnx_to_physical_buoy_display_alert_and_applied_receipt_rtt": summarize_ms(phys_buoy_alert_rtt_ms),
            "physical_buoy_ack_to_qnx_sync_ack_and_applied_receipt_rtt": summarize_ms(phys_buoy_ack_sync_rtt_ms),
        },
        "lan_loss_and_recovery": {
            "state_on_lan_loss": st_lan_loss["state"],
            "buoy_received_display_unavailable": got_buoy_unavail is not None,
            "state_after_fresh_reconnect": st_recovered["state"],
        },
        "gateway_outage_verified": False,
        "wan_outage_verified": False,
        "ack_source": "serial",
        "all_passed": (
            len(phys_buoy_alert_rtt_ms) == 5
            and len(phys_buoy_ack_sync_rtt_ms) == 5
            and st_lan_loss["state"] == "unavailable"
            and got_buoy_unavail is not None
            and st_recovered["state"] == "normal"
        ),
    }
    print(json.dumps(result, indent=2))
    return 0 if result["all_passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
