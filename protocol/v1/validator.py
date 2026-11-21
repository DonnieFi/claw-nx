#!/usr/bin/env python3
"""Minimal stdlib-only validator and scenario runner for claw-nx protocol v1."""

from __future__ import annotations

import argparse
import copy
import hashlib
import hmac
import json
import math
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
SCHEMA_PATH = HERE / "schema.json"
FIXTURES_DIR = HERE / "fixtures"
VALID_DIR = FIXTURES_DIR / "valid"
KEYRING_PATH = FIXTURES_DIR / "test_keyring.json"
SCENARIOS_PATH = FIXTURES_DIR / "scenarios.json"


def load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


SCHEMA = load_json(SCHEMA_PATH)
SCHEMA_VERSION = SCHEMA["schema_version"]
MAX_MESSAGE_BYTES = SCHEMA["architecture"]["max_message_bytes"]
ENUMS = SCHEMA["enums"]
UNITS = SCHEMA["units"]


def _normalize_canonical(obj: Any) -> Any:
    """Normalize whole-number floats (e.g. 46.0 -> 46) to match JS/JCS JSON serialization."""
    if isinstance(obj, dict):
        return {k: _normalize_canonical(v) for k, v in obj.items()}
    if isinstance(obj, list):
        return [_normalize_canonical(v) for v in obj]
    if isinstance(obj, float):
        if not math.isfinite(obj):
            raise ValueError("non_finite_number")
        if obj.is_integer():
            return int(obj)
    return obj


def canonical_signing_bytes(message: dict[str, Any]) -> bytes:
    """Canonical UTF-8 JSON excluding auth.mac so signatures match across Python and Node."""
    clone = copy.deepcopy(message)
    auth = clone.get("auth")
    if isinstance(auth, dict) and "mac" in auth:
        auth = dict(auth)
        auth.pop("mac", None)
        clone["auth"] = auth
    return json.dumps(
        _normalize_canonical(clone),
        sort_keys=True,
        separators=(",", ":"),
        ensure_ascii=False,
        allow_nan=False,
    ).encode("utf-8")


def compute_mac(message: dict[str, Any], secret: str) -> str:
    return hmac.new(secret.encode("utf-8"), canonical_signing_bytes(message), hashlib.sha256).hexdigest()


def sign_message(message: dict[str, Any], keyring: dict[str, dict[str, Any]]) -> dict[str, Any]:
    out = copy.deepcopy(message)
    key_id = out["auth"]["key_id"]
    out["auth"]["mac"] = compute_mac(out, keyring[key_id]["secret"])
    return out


def _is_int(val: Any) -> bool:
    return isinstance(val, int) and not isinstance(val, bool)


def _is_num(val: Any) -> bool:
    return isinstance(val, (int, float)) and not isinstance(val, bool) and math.isfinite(val)


def _is_nonempty_str(val: Any) -> bool:
    return isinstance(val, str) and len(val.strip()) > 0


def _is_iso_utc(val: Any) -> bool:
    return isinstance(val, str) and len(val) >= 20 and "T" in val and val.endswith("Z")


def validate_size(message: dict[str, Any]) -> list[str]:
    try:
        encoded = json.dumps(message, separators=(",", ":"), ensure_ascii=False, allow_nan=False).encode("utf-8")
    except (TypeError, ValueError):
        return ["invalid_json_value:non_finite_or_unserializable"]
    if len(encoded) > MAX_MESSAGE_BYTES:
        return [f"payload_too_large:{len(encoded)}>{MAX_MESSAGE_BYTES}"]
    return []


def verify_auth(message: dict[str, Any], keyring: dict[str, dict[str, Any]]) -> list[str]:
    auth = message.get("auth")
    peer_id = message.get("peer_id")
    if not isinstance(auth, dict):
        return ["unauthorized_peer:missing_auth"]
    scheme = auth.get("scheme")
    key_id = auth.get("key_id")
    mac = auth.get("mac")
    if scheme not in ENUMS["auth_scheme"] or not _is_nonempty_str(key_id) or not _is_nonempty_str(mac):
        return ["unauthorized_peer:malformed_auth"]
    entry = keyring.get(key_id)
    if entry is None:
        return ["unauthorized_peer:unknown_key_id"]
    if entry.get("peer_id") != peer_id:
        return ["unauthorized_peer:peer_key_mismatch"]
    allowed_kinds = entry.get("allowed_kinds", [])
    if message.get("kind") not in allowed_kinds:
        return ["unauthorized_peer:kind_not_permitted"]
    allowed_entities = entry.get("allowed_entities")
    if isinstance(allowed_entities, list) and message.get("kind") in ("sensor_observation", "ack_event"):
        if message.get("entity_id") not in allowed_entities:
            return ["unauthorized_peer:entity_not_permitted"]
    try:
        expected = compute_mac(message, entry["secret"])
    except (TypeError, ValueError):
        return ["invalid_json_value:non_finite_or_unserializable"]
    if not hmac.compare_digest(mac, expected):
        return ["unauthorized_peer:bad_mac"]
    return []


def validate_message(
    message: dict[str, Any],
    keyring: dict[str, dict[str, Any]] | None = None,
) -> list[str]:
    errors: list[str] = []
    if not isinstance(message, dict):
        return ["invalid_type:expected_object"]

    errors.extend(validate_size(message))

    for req in SCHEMA["envelope_required"]:
        if req not in message:
            errors.append(f"missing_field:{req}")
    if message.get("schema_version") != SCHEMA_VERSION:
        errors.append("invalid_schema_version")
    kind = message.get("kind")
    if kind not in ENUMS["kind"]:
        errors.append("invalid_kind")
        return errors
    if not _is_nonempty_str(message.get("peer_id")):
        errors.append("invalid_peer_id")
    if not _is_int(message.get("sent_mono_ms")) or message["sent_mono_ms"] < 0:
        errors.append("invalid_sent_mono_ms")
    if not _is_iso_utc(message.get("sent_utc")):
        errors.append("invalid_sent_utc")

    if keyring is not None:
        errors.extend(verify_auth(message, keyring))

    msg_spec = SCHEMA["messages"][kind]
    for req in msg_spec["required"]:
        if req not in message:
            errors.append(f"missing_field:{req}")
    if errors:
        return errors

    if kind == "capability_manifest":
        devices = message["devices"]
        if not isinstance(devices, list) or not devices:
            errors.append("invalid_devices")
        else:
            seen_entities: set[str] = set()
            for dev in devices:
                if not isinstance(dev, dict):
                    errors.append("device_invalid:expected_object")
                    continue
                for req in msg_spec["device_required"]:
                    if req not in dev:
                        errors.append(f"device_missing:{req}")
                for str_field in ("device_id", "entity_id", "capability", "permission_basis"):
                    if not _is_nonempty_str(dev.get(str_field)):
                        errors.append(f"device_invalid:{str_field}")
                if dev.get("locality") not in ENUMS["locality"]:
                    errors.append("invalid_locality")
                if dev.get("demo_scope") not in ENUMS["demo_scope"]:
                    errors.append("invalid_demo_scope")
                if not isinstance(dev.get("required_for_local_control"), bool):
                    errors.append("invalid_required_for_local_control")
                if dev.get("locality") == "wan" and dev.get("required_for_local_control"):
                    errors.append("wan_cannot_be_required_for_local_control")
                if dev.get("capability") == "camera_metadata" and dev.get("demo_scope") != "extension_only":
                    errors.append("camera_must_be_extension_only")
                dev_units = dev.get("units")
                if not isinstance(dev_units, dict):
                    errors.append("device_invalid:units")
                else:
                    for metric, unit in dev_units.items():
                        if metric not in UNITS or unit != UNITS[metric]:
                            errors.append(f"device_invalid_unit:{metric}")
                eid = dev.get("entity_id")
                if eid in seen_entities:
                    errors.append(f"duplicate_entity_id:{eid}")
                if isinstance(eid, str):
                    seen_entities.add(eid)

    elif kind == "sensor_observation":
        if message["peer_id"] != message["device_id"] and not message["peer_id"].startswith("adapter."):
            errors.append("unauthorized_peer:device_id_mismatch")
        if message["location_scope"] not in ENUMS["location_scope"]:
            errors.append("invalid_location_scope")
        if message["locality"] not in ENUMS["locality"]:
            errors.append("invalid_locality")
        if not _is_nonempty_str(message["boot_id"]) or not _is_int(message["seq"]) or message["seq"] < 1:
            errors.append("invalid_sequence")
        if not _is_int(message["observed_mono_ms"]) or message["observed_mono_ms"] < 0:
            errors.append("invalid_observed_mono_ms")
        if not _is_iso_utc(message["observed_utc"]):
            errors.append("invalid_observed_utc")
        if not _is_int(message["freshness_ttl_ms"]) or message["freshness_ttl_ms"] <= 0:
            errors.append("invalid_freshness_ttl_ms")
        if message["quality"] not in ENUMS["quality"]:
            errors.append("invalid_quality")
        readings = message["readings"]
        units = message["units"]
        if not isinstance(readings, dict) or not isinstance(units, dict):
            errors.append("invalid_readings_or_units")
        else:
            if message["quality"] != "unavailable" and "temp_c" not in readings:
                errors.append("missing_reading:temp_c")
            for metric, val in readings.items():
                if not _is_num(val):
                    errors.append(f"invalid_reading_value:{metric}")
                if metric not in UNITS or units.get(metric) != UNITS[metric]:
                    errors.append(f"invalid_unit:{metric}")

    elif kind == "actuator_command":
        for str_field in ("command_id", "target_device_id", "target_entity_id", "action", "idempotency_key"):
            if not _is_nonempty_str(message[str_field]):
                errors.append(f"invalid_{str_field}")
        if not isinstance(message["params"], dict):
            errors.append("invalid_params")
        if message["locality"] not in ENUMS["locality"]:
            errors.append("invalid_locality")
        if not _is_int(message["event_id"]) or message["event_id"] < 0:
            errors.append("invalid_event_id")
        if not _is_int(message["revision"]) or message["revision"] < 1:
            errors.append("invalid_revision")
        if not _is_int(message["issued_mono_ms"]) or not _is_int(message["expires_mono_ms"]):
            errors.append("invalid_command_timestamps")
        elif message["expires_mono_ms"] <= message["issued_mono_ms"]:
            errors.append("invalid_expiry_window")
        if not _is_iso_utc(message["issued_utc"]) or not _is_iso_utc(message["expires_utc"]):
            errors.append("invalid_command_utc")

    elif kind == "command_receipt":
        if message["peer_id"] != message["device_id"]:
            errors.append("unauthorized_peer:receipt_device_mismatch")
        if message["stage"] not in ENUMS["receipt_stage"]:
            errors.append("invalid_receipt_stage")
        if not _is_int(message["event_id"]) or not _is_int(message["revision"]):
            errors.append("invalid_receipt_event")
        if not _is_int(message["applied_mono_ms"]) or message["applied_mono_ms"] < 0:
            errors.append("invalid_applied_mono_ms")

    elif kind == "ack_event":
        if message["peer_id"] != message["device_id"]:
            errors.append("unauthorized_peer:ack_device_mismatch")
        if not _is_int(message["event_id"]) or message["event_id"] < 1:
            errors.append("invalid_event_id")
        if not _is_int(message["revision"]) or message["revision"] < 1:
            errors.append("invalid_revision")
        if not _is_nonempty_str(message["boot_id"]) or not _is_int(message["seq"]) or message["seq"] < 1:
            errors.append("invalid_sequence")
        if not _is_int(message["acked_mono_ms"]) or not _is_iso_utc(message["acked_utc"]):
            errors.append("invalid_ack_timestamps")

    elif kind == "camera_metadata":
        if message["demo_scope"] != "extension_only":
            errors.append("camera_must_be_extension_only")
        if not _is_int(message["width"]) or not _is_int(message["height"]) or message["width"] <= 0 or message["height"] <= 0:
            errors.append("invalid_camera_dimensions")

    elif kind == "state_snapshot":
        if not _is_nonempty_str(message["qnx_boot_id"]) or not _is_int(message["snapshot_seq"]) or message["snapshot_seq"] < 1:
            errors.append("invalid_snapshot_identity")
        if not _is_int(message["captured_mono_ms"]) or message["captured_mono_ms"] < 0 or not _is_iso_utc(message["captured_utc"]):
            errors.append("invalid_snapshot_timestamps")
        if not isinstance(message["devices"], list) or not all(isinstance(d, dict) for d in message["devices"]):
            errors.append("invalid_snapshot_devices")
        if not _is_int(message["outbox_watermark"]) or message["outbox_watermark"] < 0:
            errors.append("invalid_outbox_watermark")
        if message["suppress_obsolete_urgent"] is not True:
            errors.append("snapshot_must_suppress_obsolete_urgent")
        outdoor = message["outdoor_context"]
        if not isinstance(outdoor, dict) or outdoor.get("status") not in ENUMS["outdoor_status"]:
            errors.append("invalid_outdoor_context")
        incident = message["active_incident"]
        if (
            not isinstance(incident, dict)
            or incident.get("state") not in ENUMS["incident_state"]
            or incident.get("classification") not in ENUMS["incident_classification"]
            or not isinstance(incident.get("acked"), bool)
        ):
            errors.append("invalid_active_incident")

    return errors


@dataclass
class SensorTrack:
    boot_id: str
    last_seq: int
    last_observed_mono_ms: int
    freshness_ttl_ms: int
    location_scope: str


@dataclass
class FixtureReplayTracker:
    """Stateful protocol guard validating ordering, reboot, freshness, and command expiry."""

    keyring: dict[str, dict[str, Any]]
    sensors: dict[str, SensorTrack] = field(default_factory=dict)
    active_event_id: int = 0
    active_revision: int = 0
    seen_idempotency_keys: set[str] = field(default_factory=set)

    def ingest_observation(self, message: dict[str, Any], now_mono_ms: int) -> dict[str, Any]:
        errors = validate_message(message, self.keyring)
        if errors:
            return {"status": "rejected", "reason": errors[0], "errors": errors}

        entity_id = message["entity_id"]
        boot_id = message["boot_id"]
        seq = message["seq"]
        observed = message["observed_mono_ms"]
        ttl = message["freshness_ttl_ms"]
        scope = message["location_scope"]

        prev = self.sensors.get(entity_id)
        reboot_detected = False
        if prev is not None:
            if boot_id == prev.boot_id:
                if seq == prev.last_seq:
                    return {"status": "ignored", "reason": "duplicate_observation"}
                if seq < prev.last_seq:
                    return {"status": "rejected", "reason": "out_of_order_observation"}
            else:
                if seq != 1:
                    return {"status": "rejected", "reason": "reboot_expected_seq_1"}
                reboot_detected = True

        self.sensors[entity_id] = SensorTrack(
            boot_id=boot_id,
            last_seq=seq,
            last_observed_mono_ms=observed,
            freshness_ttl_ms=ttl,
            location_scope=scope,
        )

        if message["quality"] == "unavailable":
            return {
                "status": "unavailable",
                "reason": "reported_unavailable",
                "counts_as_cooling": False,
                "suppresses_indoor_alert": False,
            }

        if now_mono_ms - observed > ttl:
            return {
                "status": "stale",
                "reason": "freshness_ttl_expired",
                "counts_as_cooling": False,
                "suppresses_indoor_alert": False,
            }

        return {
            "status": "accepted_after_reboot" if reboot_detected else "accepted",
            "reason": "reboot_detected" if reboot_detected else "fresh",
            "freshness": "fresh",
        }

    def evaluate_sensor_freshness(self, entity_id: str, now_mono_ms: int, location_scope: str) -> dict[str, Any]:
        track = self.sensors.get(entity_id)
        if track is None:
            return {
                "status": "missing" if location_scope == "outdoor" else "unavailable",
                "reason": "no_observation",
                "counts_as_cooling": False,
                "suppresses_indoor_alert": False,
            }
        if now_mono_ms - track.last_observed_mono_ms > track.freshness_ttl_ms:
            return {
                "status": "stale" if track.location_scope == "outdoor" else "unavailable",
                "reason": "sensor_silence",
                "counts_as_cooling": False,
                "suppresses_indoor_alert": False,
            }
        return {"status": "fresh", "reason": "within_ttl"}

    def evaluate_command(self, message: dict[str, Any], now_mono_ms: int) -> dict[str, Any]:
        errors = validate_message(message, self.keyring)
        if errors:
            return {"status": "rejected", "reason": errors[0], "errors": errors}
        if now_mono_ms > message["expires_mono_ms"]:
            return {"status": "rejected", "reason": "stale_command"}
        ev = message["event_id"]
        rev = message["revision"]
        if ev < self.active_event_id or (ev == self.active_event_id and rev < self.active_revision):
            return {"status": "rejected", "reason": "stale_revision"}
        ikey = message["idempotency_key"]
        if ikey in self.seen_idempotency_keys:
            return {"status": "ignored", "reason": "duplicate_command"}
        self.seen_idempotency_keys.add(ikey)
        return {"status": "accepted", "reason": "valid_command"}


def run_all_checks() -> tuple[int, list[str]]:
    keyring = load_json(KEYRING_PATH)
    failures: list[str] = []
    checked = 0

    for path in sorted(VALID_DIR.glob("*.json")):
        msg = load_json(path)
        errs = validate_message(msg, keyring)
        checked += 1
        if errs:
            failures.append(f"{path.name}: {errs}")

    scenarios = load_json(SCENARIOS_PATH)["scenarios"]
    for sc in scenarios:
        checked += 1
        tracker = FixtureReplayTracker(
            keyring=keyring,
            active_event_id=sc.get("active_event_id", 0),
            active_revision=sc.get("active_revision", 0),
        )
        last_result: dict[str, Any] = {}
        for step in sc["steps"]:
            op = step["op"]
            if op == "ingest_observation":
                last_result = tracker.ingest_observation(step["message"], step["now_mono_ms"])
            elif op == "evaluate_command":
                last_result = tracker.evaluate_command(step["message"], step["now_mono_ms"])
            elif op == "check_freshness":
                last_result = tracker.evaluate_sensor_freshness(
                    step["entity_id"], step["now_mono_ms"], step["location_scope"]
                )
            else:
                failures.append(f"scenario {sc['name']}: unknown op {op}")
                continue

        for key, expected_val in sc["expect"].items():
            actual = last_result.get(key)
            if isinstance(expected_val, str) and expected_val.endswith("*"):
                if not isinstance(actual, str) or not actual.startswith(expected_val[:-1]):
                    failures.append(f"scenario {sc['name']}: {key}={actual!r}, want prefix {expected_val!r}")
            elif actual != expected_val:
                failures.append(f"scenario {sc['name']}: {key}={actual!r}, want {expected_val!r}")

    return checked, failures


def sign_all_test_fixtures() -> int:
    keyring = load_json(KEYRING_PATH)
    count = 0
    for path in sorted(VALID_DIR.glob("*.json")):
        msg = load_json(path)
        signed = sign_message(msg, keyring)
        path.write_text(json.dumps(signed, indent=2) + "\n", encoding="utf-8")
        count += 1

    data = load_json(SCENARIOS_PATH)
    for sc in data["scenarios"]:
        for step in sc["steps"]:
            msg = step.get("message")
            if isinstance(msg, dict) and step.get("sign_with_test_key", False):
                step["message"] = sign_message(msg, keyring)
                count += 1
    SCENARIOS_PATH.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    return count


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Validate claw-nx v1 protocol fixtures.")
    parser.add_argument("--check", action="store_true", help="Validate all fixtures and scenarios.")
    parser.add_argument(
        "--sign-test-fixtures",
        action="store_true",
        help="Recompute deterministic HMAC-SHA256 MACs for test fixtures using test_keyring.json.",
    )
    args = parser.parse_args(argv)

    if args.sign_test_fixtures:
        n = sign_all_test_fixtures()
        print(f"signed {n} test fixture messages")

    if args.check or not args.sign_test_fixtures:
        checked, failures = run_all_checks()
        if failures:
            for item in failures:
                print(f"FAIL: {item}", file=sys.stderr)
            return 1
        print(f"OK: validated {checked} fixtures and scenarios against schema v{SCHEMA_VERSION}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
