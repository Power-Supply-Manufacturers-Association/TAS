#!/usr/bin/env python3
"""Move Vanguard Electronics' "Shielded" out of the mount field into part.shielded.

    python3 scripts/fix_vanguard_shielded_assembly.py [--dry-run] [--backup-dir=<folder outside the repo>]

732 Vanguard Electronics magnetics (the C34000 / XT34000 / S34000 / 34000 fixed chip inductors)
store "Shielded" in magnetic.manufacturerInfo.datasheetInfo.mechanical.assemblyType, which is a
MOUNT field. MAS has the right one: datasheetInfo.part.shielded (boolean). For every Vanguard
record whose assemblyType is exactly "Shielded" this sets part.shielded = true and removes
assemblyType; "Unshielded" would set shielded = false the same way. No mount value is invented:
none of these records states smt/tht. A `mechanical` object left empty by the removal is dropped.
Any other Vanguard assemblyType (SMT, THT, ...) is a real mount value and is left alone; any
other non-mount-looking value is reported, not edited.

Each changed record gets one provenance entry (source "manual") whose `fields` name the two
paths. Every changed record is schema-validated (abort on invalid) and run through Blade Runner
(validator/build/tas_validator): a new finding aborts the run. The edit is byte-surgical: under an
exclusive flock on data/magnetics.ndjson.lock, unchanged lines are copied verbatim, only target
lines are re-serialised, the source size is checked unchanged before the swap, and a
sha256-verified backup is written first. Before/after per record goes to
staging/vanguard_shielded_assembly.json.
"""
from __future__ import annotations

import collections
import datetime
import fcntl
import hashlib
import json
import os
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from extract_tdk_cmc import _build_registry, _load_magnetic_schema  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "validator" / "build"))
import tas_validator  # noqa: E402  (Blade Runner)

REPO = Path(__file__).resolve().parents[1]
DATA = REPO / "data" / "magnetics.ndjson"
LOCK = REPO / "data" / "magnetics.ndjson.lock"
AUDIT = REPO / "staging" / "vanguard_shielded_assembly.json"
VANGUARD = "Vanguard Electronics"
SHIELDED_VALUE = {"Shielded": True, "Unshielded": False}
MOUNT_VALUES = {"SMT", "THT"}  # genuine mount values, correctly placed


def findings(record: dict) -> set[tuple[str, str]]:
    return {(f.code, str(f.severity)) for f in tas_validator.validate(record).findings}


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 22), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main(argv: list[str]) -> int:
    dry = "--dry-run" in argv
    backup_dir = next((Path(a.split("=", 1)[1]) for a in argv if a.startswith("--backup-dir=")), None)
    if not dry and backup_dir is None:
        print("--backup-dir=<folder outside the repository> is required for a real run")
        return 2
    today = datetime.date.today().isoformat()
    lock = open(LOCK, "w")
    fcntl.flock(lock, fcntl.LOCK_EX)
    size_before = DATA.stat().st_size
    if not dry:
        backup_dir.mkdir(parents=True, exist_ok=True)
        backup = backup_dir / f"magnetics.ndjson.{today}.pre-vanguard-shielded"
        shutil.copyfile(DATA, backup)
        if sha256(backup) != sha256(DATA):
            print(f"ABORT: backup {backup} does not match the data file")
            return 1
        print(f"verified backup -> {backup}")
    validator = _load_magnetic_schema(_build_registry())

    audit: dict = {"changed": [], "otherVanguardAssemblyTypes": {}, "unhandledAssemblyTypes": {}}
    others: collections.Counter = collections.Counter()
    tmp = Path(os.devnull) if dry else DATA.with_suffix(".ndjson.tmp")
    with open(DATA, "rb") as src, open(tmp, "wb") as out:
        for line_number, raw_line in enumerate(src, start=1):
            if b"assemblyType" in raw_line and VANGUARD.encode() in raw_line:
                record = json.loads(raw_line)
                info = record["magnetic"].get("manufacturerInfo") or {}
                sheet = info.get("datasheetInfo") or {}
                mech = sheet.get("mechanical") or {}
                value = mech.get("assemblyType")
                if info.get("name") == VANGUARD and value is not None:
                    if value in SHIELDED_VALUE:
                        part = sheet.get("part")
                        if part is None or "shielded" in part:
                            print(f"ABORT line {line_number} ({info.get('reference')}): part missing or shielded already set")
                            return 1
                        before = findings(json.loads(raw_line))
                        part["shielded"] = SHIELDED_VALUE[value]
                        del mech["assemblyType"]
                        if not mech:
                            del sheet["mechanical"]
                        sheet.setdefault("provenance", []).append(
                            {
                                "source": "manual",
                                "sourceName": "TAS catalogue correction",
                                "retrievedDate": today,
                                "fields": ["part.shielded", "mechanical.assemblyType"],
                            }
                        )
                        errors = list(validator.iter_errors(record["magnetic"]))
                        if errors:
                            print(f"ABORT line {line_number} ({info.get('reference')}): {errors[0].message[:160]}")
                            out.close()
                            if not dry:
                                tmp.unlink(missing_ok=True)
                            return 1
                        new = findings(record) - before
                        if new:
                            print(f"ABORT line {line_number} ({info.get('reference')}): new Blade Runner findings {sorted(new)}")
                            out.close()
                            if not dry:
                                tmp.unlink(missing_ok=True)
                            return 1
                        audit["changed"].append(
                            {"reference": info["reference"], "line": line_number,
                             "before": {"mechanical.assemblyType": value, "part.shielded": None},
                             "after": {"mechanical.assemblyType": None, "part.shielded": SHIELDED_VALUE[value]}}
                        )
                        out.write(json.dumps(record, ensure_ascii=False, separators=(",", ":")).encode("utf-8") + b"\n")
                        continue
                    others[value] += 1
            out.write(raw_line)
        out.flush()
        if not dry:
            os.fsync(out.fileno())

    audit["otherVanguardAssemblyTypes"] = {k: v for k, v in others.items() if k in MOUNT_VALUES}
    audit["unhandledAssemblyTypes"] = {k: v for k, v in others.items() if k not in MOUNT_VALUES}
    print(f"{len(audit['changed'])} Vanguard records moved from assemblyType to part.shielded")
    print(f"left alone (genuine mount values): {audit['otherVanguardAssemblyTypes']}")
    print(f"UNHANDLED (reported, not edited): {audit['unhandledAssemblyTypes']}")
    if dry:
        print("--dry-run: nothing replaced")
        return 0
    if DATA.stat().st_size != size_before:
        tmp.unlink(missing_ok=True)
        print("ABORT: data/magnetics.ndjson changed size while this ran; nothing replaced")
        return 1
    os.replace(tmp, DATA)
    AUDIT.write_text(json.dumps(audit, indent=1, ensure_ascii=False), encoding="utf-8")
    print(f"replaced {DATA}\naudit -> {AUDIT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
