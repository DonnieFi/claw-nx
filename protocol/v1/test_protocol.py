#!/usr/bin/env python3
"""Executable contract tests for claw-nx protocol v1."""

from __future__ import annotations

import copy
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import validator  # noqa: E402


class ProtocolV1Tests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.keyring = validator.load_json(validator.KEYRING_PATH)

    def test_schema_declares_rtos_no_dds_and_locality_split(self) -> None:
        arch = validator.SCHEMA["architecture"]
        self.assertEqual(arch["runtime"], "qnx-8.0-rtos")
        self.assertFalse(arch["dds_rtps_required"])
        self.assertEqual(arch["max_message_bytes"], 2048)
        deps = validator.SCHEMA["dependencies"]
        self.assertIn("esp8266_dht11", deps["local_lan"])
        self.assertIn("claw_buoy", deps["local_lan"])
        self.assertIn("light_actuator", deps["local_lan"])
        self.assertIn("outdoor_weather", deps["wan"])
        self.assertIn("openclaw_adapter", deps["wan"])

    def test_all_valid_fixtures_and_scenarios_pass(self) -> None:
        checked, failures = validator.run_all_checks()
        self.assertEqual(failures, [], f"Fixture failures: {failures}")
        self.assertGreaterEqual(checked, 25)

    def test_outdoor_observation_has_same_core_fields_as_room_sensor(self) -> None:
        room = validator.load_json(validator.VALID_DIR / "obs_esp8266_room.json")
        outdoor = validator.load_json(validator.VALID_DIR / "obs_outdoor_fresh.json")
        required = set(validator.SCHEMA["messages"]["sensor_observation"]["required"])
        self.assertTrue(required.issubset(room.keys()))
        self.assertTrue(required.issubset(outdoor.keys()))
        self.assertEqual(room["location_scope"], "indoor")
        self.assertEqual(outdoor["location_scope"], "outdoor")
        self.assertEqual(room["locality"], "local_lan")
        self.assertEqual(outdoor["locality"], "wan")

    def test_capability_manifest_enforces_local_vs_wan_and_camera_scope(self) -> None:
        manifest = validator.load_json(validator.VALID_DIR / "capability_manifest.json")
        by_cap = {d["capability"]: d for d in manifest["devices"]}
        self.assertTrue(by_cap["esp8266_dht11"]["required_for_local_control"])
        self.assertTrue(by_cap["claw_buoy"]["required_for_local_control"])
        self.assertTrue(by_cap["light_actuator"]["required_for_local_control"])
        self.assertFalse(by_cap["outdoor_weather"]["required_for_local_control"])
        self.assertEqual(by_cap["outdoor_weather"]["permission_basis"], "neighbor_permission_granted")
        self.assertEqual(by_cap["camera_metadata"]["demo_scope"], "extension_only")

        bad = copy.deepcopy(manifest)
        for dev in bad["devices"]:
            if dev["capability"] == "outdoor_weather":
                dev["required_for_local_control"] = True
        bad = validator.sign_message(bad, self.keyring)
        self.assertIn("wan_cannot_be_required_for_local_control", validator.validate_message(bad, self.keyring))

    def test_oversized_payload_rejected(self) -> None:
        cmd = validator.load_json(validator.VALID_DIR / "cmd_buoy_warning1.json")
        oversized = copy.deepcopy(cmd)
        oversized["params"]["caption"] = "x" * 2200
        oversized = validator.sign_message(oversized, self.keyring)
        errs = validator.validate_message(oversized, self.keyring)
        self.assertTrue(any(e.startswith("payload_too_large:") for e in errs), errs)

    def test_reboot_with_nonzero_seq_rejected(self) -> None:
        obs = validator.load_json(validator.VALID_DIR / "obs_esp8266_room.json")
        tracker = validator.FixtureReplayTracker(keyring=self.keyring)
        r1 = tracker.ingest_observation(obs, now_mono_ms=10050)
        self.assertEqual(r1["status"], "accepted")

        bad_reboot = copy.deepcopy(obs)
        bad_reboot["boot_id"] = "esp-boot-002"
        bad_reboot["seq"] = 4
        bad_reboot = validator.sign_message(bad_reboot, self.keyring)
        r2 = tracker.ingest_observation(bad_reboot, now_mono_ms=15050)
        self.assertEqual(r2["status"], "rejected")
        self.assertEqual(r2["reason"], "reboot_expected_seq_1")

    def test_tampering_after_signing_fails_hmac(self) -> None:
        obs = validator.load_json(validator.VALID_DIR / "obs_esp8266_room.json")
        tampered = copy.deepcopy(obs)
        tampered["readings"]["temp_c"] = 18.0
        errs = validator.validate_message(tampered, self.keyring)
        self.assertIn("unauthorized_peer:bad_mac", errs)

    def test_non_ascii_utf8_canonical_signing_and_non_finite_rejection(self) -> None:
        cmd = validator.load_json(validator.VALID_DIR / "cmd_buoy_warning1.json")
        non_ascii = copy.deepcopy(cmd)
        non_ascii["params"]["caption"] = "27.4°C — Dex alert!"
        raw = validator.canonical_signing_bytes(non_ascii)
        self.assertIn("27.4°C — Dex alert!".encode("utf-8"), raw)
        signed = validator.sign_message(non_ascii, self.keyring)
        self.assertEqual(validator.validate_message(signed, self.keyring), [])

        obs = validator.load_json(validator.VALID_DIR / "obs_esp8266_room.json")
        bad_nan = copy.deepcopy(obs)
        bad_nan["readings"]["temp_c"] = float("nan")
        errs = validator.validate_message(bad_nan, self.keyring)
        self.assertTrue(any("non_finite" in e for e in errs), errs)

    def test_cross_entity_spoofing_and_malformed_manifest_rejected(self) -> None:
        obs = validator.load_json(validator.VALID_DIR / "obs_esp8266_room.json")
        spoof = copy.deepcopy(obs)
        spoof["entity_id"] = "outdoor.halifax.robieandnorth"
        spoof = validator.sign_message(spoof, self.keyring)
        errs = validator.validate_message(spoof, self.keyring)
        self.assertIn("unauthorized_peer:entity_not_permitted", errs)

        manifest = validator.load_json(validator.VALID_DIR / "capability_manifest.json")
        bad_manifest = copy.deepcopy(manifest)
        bad_manifest["devices"].append("not-an-object")
        bad_manifest = validator.sign_message(bad_manifest, self.keyring)
        errs = validator.validate_message(bad_manifest, self.keyring)
        self.assertIn("device_invalid:expected_object", errs)


if __name__ == "__main__":
    unittest.main()
