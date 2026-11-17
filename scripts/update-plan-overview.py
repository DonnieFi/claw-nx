#!/usr/bin/env python3
"""Refresh the bead snapshot inside docs/overview.html from the local beads DB.

The page is a hand-curated view: columns, feature cards and the per-bead
"stand"/"foot" prose are editorial. Only the facts come from bd, so this
script rewrites the embedded DATA bead array and leaves everything else
(including existing prose for beads that are still present) untouched.

Usage:  python3 scripts/update-plan-overview.py [--check]

--check  exit non-zero if the page is stale, without writing.
"""

from __future__ import annotations

import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAGE = ROOT / "docs" / "overview.html"
PREFIX = "claw-nx-pxl"


def short(issue_id: str) -> str:
    return issue_id.replace(PREFIX, "pxl", 1)


def load_beads() -> list[dict]:
    out = subprocess.run(
        ["bd", "list", "--all", "-n", "0", "--json"],
        cwd=ROOT, check=True, capture_output=True, text=True,
    ).stdout
    issues = json.loads(out)
    return [
        i for i in issues
        if i["id"] == PREFIX or i["id"].startswith(PREFIX + ".")
    ]


def blockers_of(issue: dict) -> list[str]:
    out = []
    for dep in issue.get("dependencies") or []:
        if dep.get("type") != "blocks":
            continue
        # "blocks" rows are stored on the blocked issue, naming what must land first.
        if dep.get("issue_id") == issue["id"]:
            out.append(short(dep["depends_on_id"]))
    return out


def default_stand(issue: dict, blockers: list[str]) -> str:
    if issue["status"] == "closed":
        return "Closed."
    if blockers:
        return "Waiting on " + ", ".join(blockers) + "."
    return "Next. Nothing blocks it."


def main() -> int:
    check_only = "--check" in sys.argv
    html = PAGE.read_text()

    match = re.search(r"const DATA = (\{.*?\});\n", html, re.S)
    if not match:
        print("could not find the DATA block in docs/overview.html", file=sys.stderr)
        return 2
    data = json.loads(match.group(1))

    previous = {b["id"]: b for b in data["beads"]}
    issues = load_beads()

    beads = []
    for issue in issues:
        sid = short(issue["id"])
        old = previous.get(issue["id"], {})
        blockers = blockers_of(issue)
        entry = {
            "id": issue["id"],
            "short": sid,
            "title": issue["title"],
            "status": issue["status"],
            "priority": issue["priority"],
            "type": issue["issue_type"],
            "parent": short(issue["parent"]) if issue.get("parent") else "",
            "blockers": blockers,
            "description": issue.get("description") or "",
            "acceptance": issue.get("acceptance_criteria") or "",
            "notes": issue.get("notes") or "",
            "stand": old.get("stand") or default_stand(issue, blockers),
            "foot": old.get("foot", ""),
        }
        beads.append(entry)

    # Keep the epic first, then the numeric order the page already used.
    def sort_key(b):
        if b["id"] == PREFIX:
            return (-1, 0)
        tail = b["id"].rsplit(".", 1)[-1]
        return (0, int(tail) if tail.isdigit() else 999)

    beads.sort(key=sort_key)

    changed = []
    for b in beads:
        old = previous.get(b["id"])
        if not old:
            changed.append("added    " + b["id"] + " [" + b["status"] + "]")
        elif old.get("status") != b["status"]:
            changed.append(
                "status   " + b["id"] + " " + str(old.get("status")) + " -> " + b["status"]
            )
        elif old.get("title") != b["title"]:
            changed.append("retitled " + b["id"])
    for b in data["beads"]:
        if b["id"] not in {x["id"] for x in beads}:
            changed.append("dropped  " + b["id"])

    data["beads"] = beads
    payload = json.dumps(data, ensure_ascii=False, separators=(",", ":"))

    if check_only:
        if payload != match.group(1):
            print("docs/overview.html is stale:")
            for line in changed or ["(content differs, no status/title change)"]:
                print("  " + line)
            return 1
        print("docs/overview.html is current (" + str(len(beads)) + " beads).")
        return 0

    if payload == match.group(1):
        print("no changes")
        return 0

    PAGE.write_text(html[: match.start(1)] + payload + html[match.end(1):])
    print("updated docs/overview.html (" + str(len(beads)) + " beads)")
    for line in changed:
        print("  " + line)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
