#!/usr/bin/env python3
"""Referential-integrity validation for CIAS bricks and TAS topologies.

JSON Schema (draft 2020-12) validates structure but cannot cross-check names:
that a portBinding names a port the brick actually declares, that a
{stage, component} reference resolves, that a declared port is ever wired, etc.
This module does that pass.

Usage:
    python3 scripts/validate_topology.py                 # examples/ + data/circuits.ndjson
    python3 scripts/validate_topology.py path/to/tas.json ...

Exit code is non-zero if any integrity error is found. Bricks referenced by URI
string (not inlined) are opaque here; their port/component checks are skipped
(reported as an informational note, never silently).
"""
from __future__ import annotations

import json
import sys
from enum import Enum
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]


class Check(str, Enum):
    """Fixed codes for the simulation.stimulus waveform checks.

    Callers decide on these codes, never on the message wording.
    """
    UNKNOWN_WAVEFORM_TYPE = "unknownWaveformType"
    LEVELS_EQUAL = "levelsEqual"
    REFERENCE_UNKNOWN_COMPONENT = "referenceUnknownComponent"
    REFERENCE_UNKNOWN_PIN = "referenceUnknownPin"
    SCHEDULE_NOT_ASCENDING = "scheduleNotAscending"
    LINE_FREQUENCY_MISMATCH = "lineFrequencyMismatch"
    LINE_FREQUENCY_SPEC_MISSING = "lineFrequencySpecMissing"
    LINE_FREQUENCY_OUTSIDE_SPEC = "lineFrequencyOutsideSpec"
    INPUT_TYPE_NOT_AC = "inputTypeNotAc"
    LINE_REFERENCE_UNKNOWN_KIND = "lineReferenceUnknownKind"
    LINE_REFERENCE_PORT_NOT_AC_INPUT = "lineReferencePortNotAcInput"
    LINE_REFERENCE_SAME_PORT = "lineReferenceSamePort"
    PHASE_TO_NEUTRAL_NOT_THREE_PHASE = "phaseToNeutralNotThreePhase"


class Finding(str):
    """An integrity error: the message (a plain str, as before) plus an optional
    fixed `code` (a Check). Errors without a code are the older name checks."""
    code: "Check | None"

    def __new__(cls, message: str, code: "Check | None" = None):
        obj = super().__new__(cls, message)
        obj.code = code
        return obj


# ---------------------------------------------------------------------------
# CIAS brick integrity
# ---------------------------------------------------------------------------

def validate_cias_brick(brick: dict, where: str = "") -> list[str]:
    """Return a list of integrity errors for one inline CIAS brick."""
    errs: list[str] = []
    p = f"{where}: " if where else ""

    ports = [pt["name"] for pt in brick.get("ports", [])]
    comps = [c["name"] for c in brick.get("components", [])]
    conns = [c["name"] for c in brick.get("connections", [])]

    for label, names in (("port", ports), ("component", comps), ("connection", conns)):
        seen = set()
        for n in names:
            if n in seen:
                errs.append(f"{p}duplicate {label} name {n!r}")
            seen.add(n)

    port_set, comp_set = set(ports), set(comps)
    exposed: set[str] = set()
    for conn in brick.get("connections", []):
        for ep in conn.get("endpoints", []):
            if "component" in ep:
                if ep["component"] not in comp_set:
                    errs.append(f"{p}connection {conn['name']!r} endpoint references "
                                f"unknown component {ep['component']!r}")
            elif "port" in ep:
                if ep["port"] not in port_set:
                    errs.append(f"{p}connection {conn['name']!r} endpoint references "
                                f"undeclared port {ep['port']!r}")
                exposed.add(ep["port"])

    for pt in ports:
        if pt not in exposed:
            errs.append(f"{p}port {pt!r} is declared but never wired by any connection")

    return errs


# ---------------------------------------------------------------------------
# TAS topology integrity
# ---------------------------------------------------------------------------

def _brick_of(stage: dict):
    """Inline brick dict, or None if the stage references a brick by URI."""
    c = stage.get("circuit")
    return c if isinstance(c, dict) else None


def validate_tas(doc: dict) -> tuple[list[str], list[str]]:
    """Return (errors, notes) for a full TAS document."""
    errs: list[str] = []
    notes: list[str] = []
    topo = doc.get("topology", {})
    stages = topo.get("stages", [])

    # stage names unique
    stage_names = [s["name"] for s in stages]
    if len(stage_names) != len(set(stage_names)):
        errs.append(f"duplicate stage name(s): {sorted(_dups(stage_names))}")

    # per-stage brick maps (ports/components) for cross-checking, None if URI
    brick_ports: dict[str, set | None] = {}
    brick_comps: dict[str, set | None] = {}
    brick_pins: dict[str, set | None] = {}   # {(component, pin)} named in the brick's connections
    for s in stages:
        name = s["name"]
        b = _brick_of(s)
        if b is None:
            brick_ports[name] = None
            brick_comps[name] = None
            brick_pins[name] = None
            if "circuit" in s:
                notes.append(f"stage {name!r} references a brick by URI "
                             f"({s['circuit']!r}); port/component checks skipped")
            continue
        errs += validate_cias_brick(b, where=f"stage {name!r} brick")
        brick_ports[name] = {pt["name"] for pt in b.get("ports", [])}
        brick_comps[name] = {c["name"] for c in b.get("components", [])}
        brick_pins[name] = {(ep["component"], ep["pin"])
                            for conn in b.get("connections", [])
                            for ep in conn.get("endpoints", [])
                            if "component" in ep and "pin" in ep}

        # portBindings must name ports the brick declares
        bindings = []
        if "inputPort" in s:
            bindings.append(s["inputPort"])
        if "outputPort" in s:
            bindings.append(s["outputPort"])
        bindings += s.get("outputPorts", [])
        bindings += s.get("ports", [])   # physicalControl
        for bd in bindings:
            if bd["port"] not in brick_ports[name]:
                errs.append(f"stage {name!r} binds port {bd['port']!r} "
                            f"not declared by its brick")

    # inter-stage connections
    inter = topo.get("interStageConnections", [])
    inter_names = [c["name"] for c in inter]
    if len(inter_names) != len(set(inter_names)):
        errs.append(f"duplicate inter-stage net name(s): {sorted(_dups(inter_names))}")

    def check_stage_port(stage_name, port_name, ctx):
        if stage_name not in stage_names:
            errs.append(f"{ctx}: unknown stage {stage_name!r}")
            return
        ports = brick_ports.get(stage_name)
        if ports is not None and port_name not in ports:
            errs.append(f"{ctx}: stage {stage_name!r} has no port {port_name!r}")

    def check_stage_comp(stage_name, comp_name, ctx, code=None):
        if stage_name not in stage_names:
            errs.append(Finding(f"{ctx}: unknown stage {stage_name!r}", code))
            return
        comps = brick_comps.get(stage_name)
        if comps is not None and comp_name not in comps:
            errs.append(Finding(f"{ctx}: stage {stage_name!r} has no component {comp_name!r}",
                                code))

    for c in inter:
        for ep in c.get("endpoints", []):
            check_stage_port(ep["stage"], ep["port"], f"inter-stage net {c['name']!r}")

    # control senses/drives, simulation overrides/stimulus
    for s in stages:
        if s.get("controlImplementation") == "virtual":
            for sense in s.get("senses", []):
                if "net" in sense and sense["net"] not in inter_names:
                    errs.append(f"stage {s['name']!r} senses unknown net {sense['net']!r}")
                if "component" in sense:
                    check_stage_comp(sense["stage"], sense["component"],
                                     f"stage {s['name']!r} sense")
            for drv in s.get("drives", []):
                check_stage_comp(drv["stage"], drv["component"],
                                 f"stage {s['name']!r} drive")

    sim = doc.get("simulation", {})
    for ov in sim.get("overrides", []):
        check_stage_comp(ov["stage"], ov["component"], "simulation override")
    def check_levels_and_reference(st, w, ctx):
        """Shared by pwm and pwmSchedule: onLevel != offLevel, componentPin resolves."""
        if "onLevel" in w and "offLevel" in w and w["onLevel"] == w["offLevel"]:
            errs.append(Finding(f"{ctx}: onLevel == offLevel ({w['onLevel']}) is not a drive",
                                Check.LEVELS_EQUAL))
        ref = w.get("reference", {})
        if ref.get("kind") == "componentPin":
            check_stage_comp(st["stage"], ref["component"], f"{ctx}.reference",
                             Check.REFERENCE_UNKNOWN_COMPONENT)
            pins = brick_pins.get(st["stage"])
            if pins is not None and ref["component"] in (brick_comps.get(st["stage"]) or set()) \
                    and (ref["component"], ref["pin"]) not in pins:
                errs.append(Finding(f"{ctx}.reference: component {ref['component']!r} in stage "
                                    f"{st['stage']!r} has no connected pin {ref['pin']!r}",
                                    Check.REFERENCE_UNKNOWN_PIN))

    # input-direction externalPort nets: the AC input terminals a lineReference may name
    ac_input_ports = {c["name"] for c in inter
                      if c.get("kind") == "externalPort" and c.get("direction") == "input"}
    reqs = doc.get("inputs", {}).get("designRequirements", {})
    input_type = reqs.get("inputType")

    def check_pwm_schedule(w, ctx):
        """The pwmSchedule checks of one waveform that need no other stimulus."""
        phases = [bp.get("linePhase") for bp in w.get("schedule", [])]
        for k in range(1, len(phases)):
            if not phases[k] > phases[k - 1]:
                errs.append(Finding(
                    f"{ctx}.schedule[{k}]: linePhase {phases[k]} does not follow "
                    f"{phases[k - 1]} in strictly ascending order",
                    Check.SCHEDULE_NOT_ASCENDING))
        lref = w.get("lineReference", {})
        kind = lref.get("kind")
        if kind == "lineToLine":
            names = [("port", lref.get("port")), ("returnPort", lref.get("returnPort"))]
            if lref.get("port") == lref.get("returnPort"):
                errs.append(Finding(f"{ctx}.lineReference: port and returnPort are both "
                                    f"{lref.get('port')!r}", Check.LINE_REFERENCE_SAME_PORT))
        elif kind == "phaseToNeutral":
            names = [("port", lref.get("port"))]
            if input_type != "acThreePhase":
                errs.append(Finding(f"{ctx}.lineReference: phaseToNeutral needs inputType "
                                    f"acThreePhase, document has {input_type!r}",
                                    Check.PHASE_TO_NEUTRAL_NOT_THREE_PHASE))
        else:
            errs.append(Finding(f"{ctx}.lineReference: unknown kind {kind!r}",
                                Check.LINE_REFERENCE_UNKNOWN_KIND))
            names = []
        for field, port in names:
            if port not in ac_input_ports:
                errs.append(Finding(f"{ctx}.lineReference.{field}: {port!r} is not an "
                                    f"interStageConnections externalPort of direction input",
                                    Check.LINE_REFERENCE_PORT_NOT_AC_INPUT))

    schedules: list[tuple[str, dict]] = []
    for i, st in enumerate(sim.get("stimulus", [])):
        check_stage_comp(st["stage"], st["component"], "simulation stimulus")
        w = st.get("waveform", {})
        ctx = f"simulation.stimulus[{i}].waveform"
        wtype = w.get("type")
        if wtype == "pwm":
            check_levels_and_reference(st, w, ctx)
        elif wtype == "pwmSchedule":
            check_levels_and_reference(st, w, ctx)
            check_pwm_schedule(w, ctx)
            schedules.append((ctx, w))
        elif wtype == "constant":
            pass   # {value}: a number, nothing to cross-check beyond the stimulus target above
        else:
            errs.append(Finding(f"{ctx}: unknown waveform type {wtype!r}",
                                Check.UNKNOWN_WAVEFORM_TYPE))

    # document-level pwmSchedule checks: one line frequency, an AC input that states it
    if schedules:
        if input_type not in ("acSinglePhase", "acThreePhase"):
            errs.append(Finding(f"simulation.stimulus: pwmSchedule needs inputs.designRequirements"
                                f".inputType acSinglePhase or acThreePhase, document has "
                                f"{input_type!r}", Check.INPUT_TYPE_NOT_AC))
        freqs = sorted({w.get("lineFrequency") for _, w in schedules}, key=repr)
        if len(freqs) > 1:
            errs.append(Finding(f"simulation.stimulus: pwmSchedule drives state different "
                                f"lineFrequency values {freqs}", Check.LINE_FREQUENCY_MISMATCH))
        spec = reqs.get("lineFrequency")
        if spec is None:
            errs.append(Finding("simulation.stimulus: pwmSchedule present but inputs."
                                "designRequirements.lineFrequency is absent",
                                Check.LINE_FREQUENCY_SPEC_MISSING))
        else:
            # A range bounds on the sides it states; a nominal-only spec is the single value.
            lo, hi = spec.get("minimum"), spec.get("maximum")
            if lo is None and hi is None:
                lo = hi = spec.get("nominal")
            if lo is None and hi is None:
                errs.append(Finding("inputs.designRequirements.lineFrequency states no value",
                                    Check.LINE_FREQUENCY_SPEC_MISSING))
            else:
                for ctx, w in schedules:
                    f = w.get("lineFrequency")
                    if (lo is not None and f < lo) or (hi is not None and f > hi):
                        errs.append(Finding(f"{ctx}: lineFrequency {f} Hz outside inputs."
                                            f"designRequirements.lineFrequency [{lo}, {hi}]",
                                            Check.LINE_FREQUENCY_OUTSIDE_SPEC))

    return errs, notes


def _dups(items):
    seen, dups = set(), set()
    for i in items:
        if i in seen:
            dups.add(i)
        seen.add(i)
    return dups


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _default_targets():
    targets = sorted((REPO / "examples").glob("*.json"))
    return [("tas", p) for p in targets]


def main(argv: list[str]) -> int:
    rc = 0
    if argv:
        items = [("tas", Path(a)) for a in argv]
    else:
        items = _default_targets()
        # also check every brick in the library
        lib = REPO / "data" / "circuits.ndjson"
        if lib.exists():
            for ln, line in enumerate(lib.read_text().splitlines(), 1):
                line = line.strip()
                if not line or line.startswith("version https"):
                    continue
                brick = json.loads(line)
                errs = validate_cias_brick(brick, where=f"circuits.ndjson:{ln} ({brick.get('name')})")
                if errs:
                    rc = 1
                    print(f"FAIL brick {brick.get('name')!r}:")
                    for e in errs:
                        print(f"  - {e}")
                else:
                    print(f"OK   brick {brick.get('name')!r}")

    for _, path in items:
        doc = json.loads(path.read_text())
        errs, notes = validate_tas(doc)
        for n in notes:
            print(f"NOTE {path.name}: {n}")
        if errs:
            rc = 1
            print(f"FAIL {path.name}: {len(errs)} integrity error(s)")
            for e in errs:
                print(f"  - {e}")
        else:
            print(f"OK   {path.name}")
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
