#!/usr/bin/env python3
"""Standalone low-priority outdoor weather ingress process for claw-nx (claw-nx-pxl.21).

Fetches a local Ambient Weather personal weather station in Downtown Halifax
using only the Python 3 standard library so it runs on both Linux and QNX 8.0 without pip.
Emits signed canonical protocol/v1 sensor_observation UDP frames (<= 2048 bytes) with strict
bounded HTTP timeouts so a stalled WAN fetch can never block indoor QNX rule evaluation.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import hmac
import http.client
import json
import math
import os
import socket
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
from pathlib import Path
from typing import Any

DEFAULT_API_URL = "https://rt.ambientweather.net/v1/devices"
DEFAULT_STATION = ""
DEFAULT_PEER_ID = "adapter.weather.downtown"
DEFAULT_DEVICE_ID = "weather.downtown"
DEFAULT_ENTITY_ID = "outdoor.halifax.downtown"
DEFAULT_KEY_ID = "weather-adapter"
DEFAULT_SECRET_ENV = "CLAWX_WEATHER_SECRET"
DEFAULT_FRESHNESS_TTL_MS = 600_000
MAX_MESSAGE_BYTES = 2048
MAX_HTTP_BODY_BYTES = 65_536
MIN_VALID_EPOCH_S = 1_000_000_000.0   # 2001-09-09 UTC
MAX_VALID_EPOCH_S = 4_102_444_800.0   # 2100-01-01 UTC


class _NoRedirectHandler(urllib.request.HTTPRedirectHandler):
    """Blocks redirects so query-string API keys are never forwarded to another host."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):  # type: ignore[override]
        raise urllib.error.URLError("redirect_blocked")


_HTTP_OPENER = urllib.request.build_opener(_NoRedirectHandler())
_LOCAL_HTTP_OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}), _NoRedirectHandler())


def _opener_for_url(url: str) -> urllib.request.OpenerDirector:
    host = (urllib.parse.urlsplit(url).hostname or "").lower()
    if host in ("127.0.0.1", "localhost", "::1"):
        return _LOCAL_HTTP_OPENER
    return _HTTP_OPENER


def load_env(path: Path) -> None:
    """Loads KEY=VALUE pairs from a local .env file without overriding existing env vars."""
    if not path.is_file():
        return
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        os.environ.setdefault(key.strip(), value.strip().strip("'\""))


def normalize_numbers(obj: Any) -> Any:
    """Normalizes finite whole-number floats to int for cross-language canonical HMAC parity."""
    if isinstance(obj, bool) or obj is None:
        return obj
    if isinstance(obj, float):
        if not math.isfinite(obj):
            raise ValueError("non_finite_number")
        if obj.is_integer():
            return int(obj)
        return obj
    if isinstance(obj, dict):
        return {k: normalize_numbers(v) for k, v in obj.items()}
    if isinstance(obj, list):
        return [normalize_numbers(v) for v in obj]
    return obj


def canonical_signing_bytes(msg: dict[str, Any]) -> bytes:
    """Serializes message as sorted-key compact UTF-8 JSON without auth.mac."""
    clone = {k: v for k, v in msg.items() if k != "auth"}
    auth = msg.get("auth")
    if isinstance(auth, dict):
        clone["auth"] = {k: v for k, v in auth.items() if k != "mac"}
    normalized = normalize_numbers(clone)
    return json.dumps(
        normalized,
        sort_keys=True,
        separators=(",", ":"),
        ensure_ascii=False,
        allow_nan=False,
    ).encode("utf-8")


def sign_frame(msg: dict[str, Any], secret: str) -> bytes:
    """Signs a protocol/v1 message with HMAC-SHA256 and returns compact UTF-8 wire bytes."""
    payload = canonical_signing_bytes(msg)
    mac = hmac.new(secret.encode("utf-8"), payload, hashlib.sha256).hexdigest()
    signed = dict(msg)
    signed["auth"] = {
        "key_id": msg["auth"]["key_id"],
        "mac": mac,
        "scheme": "hmac-sha256",
    }
    wire = json.dumps(
        normalize_numbers(signed),
        sort_keys=True,
        separators=(",", ":"),
        ensure_ascii=False,
        allow_nan=False,
    ).encode("utf-8")
    if len(wire) > MAX_MESSAGE_BYTES:
        raise ValueError(f"frame_too_large:{len(wire)}")
    return wire


def _utc_iso(epoch_s: float) -> str:
    dt = datetime.datetime.fromtimestamp(epoch_s, tz=datetime.timezone.utc)
    return dt.strftime("%Y-%m-%dT%H:%M:%SZ")


def _parse_obs_epoch_s(last_data: dict[str, Any]) -> tuple[float, str] | None:
    """Parses Ambient station timestamp strictly; returns None if missing, invalid, or out-of-range."""
    dateutc = last_data.get("dateutc")
    if isinstance(dateutc, (int, float)) and not isinstance(dateutc, bool) and math.isfinite(dateutc):
        epoch_s = float(dateutc) / 1000.0
        if MIN_VALID_EPOCH_S <= epoch_s <= MAX_VALID_EPOCH_S:
            return epoch_s, _utc_iso(epoch_s)
    date_str = last_data.get("date")
    if isinstance(date_str, str) and date_str:
        try:
            iso = date_str[:-1] + "+00:00" if date_str.endswith("Z") else date_str
            dt = datetime.datetime.fromisoformat(iso)
            if dt.tzinfo is None:
                dt = dt.replace(tzinfo=datetime.timezone.utc)
            epoch_s = dt.timestamp()
            if MIN_VALID_EPOCH_S <= epoch_s <= MAX_VALID_EPOCH_S:
                return epoch_s, _utc_iso(epoch_s)
        except (ValueError, OverflowError):
            pass
    return None


def _finite_float(val: Any) -> float | None:
    if isinstance(val, (int, float)) and not isinstance(val, bool) and math.isfinite(float(val)):
        return float(val)
    return None


def fetch_ambient_station(
    api_url: str,
    app_key: str,
    station_key: str,
    station_name: str,
    timeout_s: float,
) -> dict[str, Any] | None:
    """Fetches Ambient realtime devices with total wall-clock deadline, no redirects, and size cap."""
    query = urllib.parse.urlencode({"applicationKey": app_key, "apiKey": station_key})
    sep = "&" if "?" in api_url else "?"
    full_url = f"{api_url}{sep}{query}"
    req = urllib.request.Request(
        full_url,
        headers={"Accept": "application/json", "User-Agent": "claw-nx-weather/1.0"},
    )
    deadline = time.monotonic() + timeout_s
    chunks: list[bytes] = []
    total = 0

    # Never leak keys in exception strings if URL open or body read fails.
    try:
        with _opener_for_url(full_url).open(req, timeout=timeout_s) as resp:
            if getattr(resp, "status", 200) != 200:
                return None
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return None
                chunk = resp.read(4096)
                if not chunk:
                    break
                total += len(chunk)
                if total > MAX_HTTP_BODY_BYTES:
                    return None
                chunks.append(chunk)
    except (urllib.error.URLError, http.client.HTTPException, TimeoutError, OSError):
        return None

    try:
        devices = json.loads(b"".join(chunks).decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None

    if not isinstance(devices, list):
        return None

    target = station_name.strip().lower()
    for dev in devices:
        if not isinstance(dev, dict):
            continue
        info = dev.get("info")
        if not isinstance(info, dict):
            continue
        name = str(info.get("name", "")).strip().lower()
        if not target or name == target:
            last_data = dev.get("lastData")
            return last_data if isinstance(last_data, dict) else None
    return None


class WeatherIngressAgent:
    """Stateful emitter maintaining boot_id, monotonic seq, and exact observation age."""

    def __init__(
        self,
        *,
        peer_id: str = DEFAULT_PEER_ID,
        device_id: str = DEFAULT_DEVICE_ID,
        entity_id: str = DEFAULT_ENTITY_ID,
        key_id: str = DEFAULT_KEY_ID,
        secret: str,
        freshness_ttl_ms: int = DEFAULT_FRESHNESS_TTL_MS,
        boot_id: str | None = None,
    ) -> None:
        self.peer_id = peer_id
        self.device_id = device_id
        self.entity_id = entity_id
        self.key_id = key_id
        self.secret = secret
        self.freshness_ttl_ms = freshness_ttl_ms
        self.boot_id = boot_id or f"wx-{uuid.uuid4().hex[:12]}"
        self.seq = 0
        self._last_sent_mono_ms = 0

    def _next_mono_pair(self, mono_now_ms: int, age_ms: int) -> tuple[int, int]:
        clamped_age = max(0, int(age_ms))
        sent_ms = max(int(mono_now_ms), clamped_age, self._last_sent_mono_ms + 1)
        obs_ms = sent_ms - clamped_age
        self._last_sent_mono_ms = sent_ms
        return obs_ms, sent_ms

    def build_observation(
        self,
        last_data: dict[str, Any] | None,
        *,
        wall_now_s: float | None = None,
        mono_now_ms: int | None = None,
    ) -> tuple[dict[str, Any], bytes]:
        """Normalizes Ambient lastData (or missing/stalled/undated None) into signed protocol/v1 bytes."""
        now_s = time.time() if wall_now_s is None else float(wall_now_s)
        m_ms = int(time.monotonic() * 1000) if mono_now_ms is None else int(mono_now_ms)
        self.seq += 1

        sent_utc = _utc_iso(now_s)
        readings: dict[str, float | int] = {}
        units: dict[str, str] = {}
        quality = "unavailable"
        obs_utc = sent_utc
        age_ms = 0

        if isinstance(last_data, dict):
            tempf = _finite_float(last_data.get("tempf"))
            humidity = _finite_float(last_data.get("humidity"))
            parsed_ts = _parse_obs_epoch_s(last_data)
            if tempf is not None and humidity is not None and parsed_ts is not None and parsed_ts[0] <= now_s + 5:
                obs_epoch_s, obs_utc = parsed_ts
                age_ms = max(0, int((now_s - obs_epoch_s) * 1000))
                quality = "ok"
                readings["temp_c"] = round((tempf - 32.0) * 5.0 / 9.0, 1)
                units["temp_c"] = "degC"
                readings["humidity_pct"] = round(humidity, 1)
                units["humidity_pct"] = "%RH"

                feels_f = _finite_float(last_data.get("feelsLike"))
                if feels_f is not None:
                    readings["feels_like_c"] = round((feels_f - 32.0) * 5.0 / 9.0, 1)
                    units["feels_like_c"] = "degC"

                dew_f = _finite_float(last_data.get("dewPoint"))
                if dew_f is not None:
                    readings["dew_point_c"] = round((dew_f - 32.0) * 5.0 / 9.0, 1)
                    units["dew_point_c"] = "degC"

                barom_in = _finite_float(last_data.get("baromrelin"))
                if barom_in is not None:
                    readings["pressure_kpa"] = round(barom_in * 3.38639, 2)
                    units["pressure_kpa"] = "kPa"

        obs_mono_ms, sent_mono_ms = self._next_mono_pair(m_ms, age_ms)
        msg: dict[str, Any] = {
            "schema_version": "1.0.0",
            "kind": "sensor_observation",
            "peer_id": self.peer_id,
            "sent_mono_ms": sent_mono_ms,
            "sent_utc": sent_utc,
            "device_id": self.device_id,
            "entity_id": self.entity_id,
            "location_scope": "outdoor",
            "locality": "wan",
            "boot_id": self.boot_id,
            "seq": self.seq,
            "observed_mono_ms": obs_mono_ms,
            "observed_utc": obs_utc,
            "freshness_ttl_ms": self.freshness_ttl_ms,
            "quality": quality,
            "readings": readings,
            "units": units,
            "auth": {
                "scheme": "hmac-sha256",
                "key_id": self.key_id,
            },
        }
        wire = sign_frame(msg, self.secret)
        return json.loads(wire.decode("utf-8")), wire


def send_udp(host: str, port: int, wire: bytes) -> None:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.sendto(wire, (host, port))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Low-priority Ambient Weather outdoor ingress for claw-nx")
    parser.add_argument("--env-file", default=str(Path(__file__).resolve().parents[2] / ".env"))
    parser.add_argument("--api-url", default=DEFAULT_API_URL)
    parser.add_argument("--station", default=DEFAULT_STATION)
    parser.add_argument("--qnx-ip", default="127.0.0.1")
    parser.add_argument("--qnx-port", type=int, default=41234)
    parser.add_argument("--peer", default=DEFAULT_PEER_ID)
    parser.add_argument("--device-id", default=DEFAULT_DEVICE_ID)
    parser.add_argument("--entity", default=DEFAULT_ENTITY_ID)
    parser.add_argument("--key-id", default=DEFAULT_KEY_ID)
    parser.add_argument("--secret-env", default=DEFAULT_SECRET_ENV)
    parser.add_argument("--ttl-ms", type=int, default=DEFAULT_FRESHNESS_TTL_MS)
    parser.add_argument("--http-timeout", type=float, default=5.0)
    parser.add_argument("--interval-s", type=float, default=60.0)
    parser.add_argument("--once", action="store_true")
    args = parser.parse_args(argv)

    # Lower process priority so WAN fetches never contend with indoor QNX rule evaluation.
    try:
        os.nice(10)
    except (AttributeError, OSError) as exc:
        print(f"[clawx-weather][WARN] os.nice(10) skipped: {exc}", file=sys.stderr)

    load_env(Path(args.env_file))
    app_key = os.environ.get("WEATHER_APP_KEY", "").strip()
    station_key = os.environ.get("WEATHER_STATION_KEY", "").strip()
    station_name = args.station.strip() or os.environ.get("WEATHER_STATION_NAME", "").strip()
    hmac_secret = os.environ.get(args.secret_env, "").strip()

    if not hmac_secret:
        print(f"[clawx-weather][ERR] missing HMAC secret in env {args.secret_env}", file=sys.stderr)
        return 2

    timeout_s = max(0.1, min(15.0, args.http_timeout))
    agent = WeatherIngressAgent(
        peer_id=args.peer,
        device_id=args.device_id,
        entity_id=args.entity,
        key_id=args.key_id,
        secret=hmac_secret,
        freshness_ttl_ms=max(1000, args.ttl_ms),
    )

    while True:
        last_data = None
        if app_key and station_key:
            last_data = fetch_ambient_station(args.api_url, app_key, station_key, station_name, timeout_s)

        msg, wire = agent.build_observation(last_data)
        try:
            send_udp(args.qnx_ip, args.qnx_port, wire)
            print(
                f"[clawx-weather][INFO] entity={agent.entity_id} seq={msg['seq']} "
                f"quality={msg['quality']} temp_c={msg['readings'].get('temp_c', 'n/a')} "
                f"age_ms={msg['sent_mono_ms'] - msg['observed_mono_ms']} bytes={len(wire)}",
                file=sys.stderr,
            )
        except OSError as exc:
            print(f"[clawx-weather][WARN] udp send failed: {exc}", file=sys.stderr)
            if args.once:
                return 1
        if args.once:
            return 0
        time.sleep(max(1.0, args.interval_s))


if __name__ == "__main__":
    raise SystemExit(main())
