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
    """Fixed codes for the simulation.stimulus waveform checks and the
    topology.gateSignalGroups checks.

    Callers decide on these codes, never on the message wording.
    """
    UNKNOWN_WAVEFORM_TYPE = "unknownWaveformType"
    NODE_STIMULUS_UNKNOWN_STAGE = "nodeStimulusUnknownStage"
    NODE_STIMULUS_UNKNOWN_NET = "nodeStimulusUnknownNet"
    NODE_STIMULUS_UNKNOWN_COMPONENT = "nodeStimulusUnknownComponent"
    NODE_STIMULUS_TARGET_TWICE = "nodeStimulusTargetTwice"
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
    # simulation.stimulus[].operatingPoints
    STIMULUS_OPERATING_POINT_UNKNOWN = "stimulusOperatingPointUnknown"
    SWITCH_STIMULUS_TWICE = "switchStimulusTwice"
    # eventWaveform
    EVENT_UNKNOWN_COMPONENT = "eventUnknownComponent"
    EVENT_UNKNOWN_PIN = "eventUnknownPin"
    EVENT_AFTER_UNDRIVEN = "eventAfterUndriven"
    EVENT_IS_A_CLOCK = "eventIsAClock"
    # inputs: sign of the input voltage (sign = polarity w.r.t. the return terminal)
    INPUT_VOLTAGE_SPEC_SIGN_UNDEFINED = "inputVoltageSpecSignUndefined"
    INPUT_VOLTAGE_SIGN_MISMATCH = "inputVoltageSignMismatch"
    # topology.gateSignalGroups (S3)
    GROUP_MEMBER_UNRESOLVED = "groupMemberUnresolved"
    GROUP_MEMBER_NOT_SWITCH = "groupMemberNotSwitch"
    GROUP_NAME_DUPLICATE = "groupNameDuplicate"
    GROUP_MEMBER_IN_TWO_GROUPS = "groupMemberInTwoGroups"
    COMPLEMENT_UNKNOWN_GROUP = "complementUnknownGroup"
    COMPLEMENT_SELF = "complementSelf"
    COMPLEMENT_ASYMMETRIC = "complementAsymmetric"
    COMPLEMENT_NAMED_TWICE = "complementNamedTwice"
    GROUP_MEMBER_UNDRIVEN = "groupMemberUndriven"
    GROUP_MEMBER_MULTIPLE_STIMULI = "groupMemberMultipleStimuli"
    GROUP_DRIVE_MISMATCH = "groupDriveMismatch"
    COMPLEMENT_DRIVE_MISMATCH = "complementDriveMismatch"
    COMPLEMENT_OVERLAP = "complementOverlap"
    COMPLEMENT_SCHEDULE_NOT_INVERSE = "complementScheduleNotInverse"
    COMPLEMENT_PERIOD_CENTER = "complementPeriodCenter"
    COMPLEMENT_PHASE_UNSTATED = "complementPhaseUnstated"


# A brick component is a switch when its part is a gate-controlled semiconductor: an inline
# PEAS document {"semiconductor": {<kind>: ...}} with <kind> in SWITCH_SAS_KINDS, or a URI
# into the TAS catalogue that holds that kind (each TAS catalogue holds one part type).
# SAS 'module' is not a switch here: it packs several switch positions under one component
# name, and a switchRef cannot name one position. Diodes, passives, PEAS 'switch' (mechanical
# switches) and nested bricks are not gate-driven switches. SAS 'rfTransistor'
# (rf_transistors.ndjson) is not one either: it is characterised and used as a linear RF
# amplifier, never driven by a PWM switchRef.
SWITCH_SAS_KINDS = frozenset({"mosfet", "igbt", "bjt", "jfet", "thyristor"})
SWITCH_CATALOGUES = frozenset({"mosfets.ndjson", "igbts.ndjson", "bjts.ndjson",
                               "jfets.ndjson", "thyristors.ndjson"})

# Complementary on-intervals may overlap by at most this much, and a pwmSchedule complement
# duty may differ from 1 - d by at most this much. Unit: fraction of one switching period
# (1e-9 of a period is 1 fs at 1 MHz). It absorbs float rounding of phase = 360 * D written
# by a generator; it is not a physical allowance. Every other comparison is exact equality.
PERIOD_FRACTION_TOLERANCE = 1e-9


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
    brick_nets: dict[str, set | None] = {}   # connections[].name of the brick
    for s in stages:
        name = s["name"]
        b = _brick_of(s)
        if b is None:
            brick_ports[name] = None
            brick_comps[name] = None
            brick_pins[name] = None
            brick_nets[name] = None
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
        brick_nets[name] = {conn["name"] for conn in b.get("connections", [])}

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

    def check_component_pin(stage, component, pin, ctx):
        """An event's component and pin exist in its stage's circuit."""
        comps, pins = brick_comps.get(stage), brick_pins.get(stage)
        if comps is None:
            return   # unknown stage (reported by the target check) or a brick by URI (noted)
        if component not in comps:
            errs.append(Finding(f"{ctx}: stage {stage!r} has no component {component!r}",
                                Check.EVENT_UNKNOWN_COMPONENT))
        elif pin is not None and (component, pin) not in pins:
            errs.append(Finding(f"{ctx}: component {component!r} in stage {stage!r} has no "
                                f"connected pin {pin!r}", Check.EVENT_UNKNOWN_PIN))

    def check_event(st, w, ctx):
        """The eventWaveform checks: components and pins resolve, 'after' names a switch that
        is driven wherever this stimulus applies, and the drive is not a clock."""
        for edge in ("turnOn", "turnOff"):
            ev, ectx = w[edge], f"{ctx}.{edge}"
            if ev["kind"] == "crossing":
                sense = ev["sense"]
                for field in ("pin", "returnPin"):
                    if field in sense:
                        check_component_pin(st["stage"], sense["component"], sense[field],
                                            f"{ectx}.sense.{field}")
                continue
            after = ev["after"]["component"]
            check_component_pin(st["stage"], after, None, f"{ectx}.after")
            for name, view in _stimuli_per_operating_point(doc):
                if st in view and not any(
                        o.get("signal") != "voltage" and o["stage"] == st["stage"]
                        and o["component"] == after for o in view):
                    errs.append(Finding(f"{ectx}.after: {after!r} has no stimulus"
                                        + _at(name), Check.EVENT_AFTER_UNDRIVEN))
        if all(w[e]["kind"] == "timed" and w[e]["after"]["component"] == st["component"]
               for e in ("turnOn", "turnOff")):
            errs.append(Finding(f"{ctx}: both edges are timed from this switch's own edges; "
                                f"that is a clock, state it as pwm", Check.EVENT_IS_A_CLOCK))

    schedules: list[tuple[str, dict]] = []
    node_targets: dict[tuple, list[int]] = {}
    switch_targets: dict[tuple, list[int]] = {}
    all_stimuli = sim.get("stimulus", [])
    op_names = {op.get("name") for op in doc.get("inputs", {}).get("operatingPoints", [])}
    for i, st in enumerate(all_stimuli):
        for n in st.get("operatingPoints", []):
            if n not in op_names:
                errs.append(Finding(f"simulation.stimulus[{i}].operatingPoints: {n!r} is not an "
                                    f"inputs.operatingPoints name",
                                    Check.STIMULUS_OPERATING_POINT_UNKNOWN))
        if st.get("signal") == "voltage":
            # nodeStimulus: a constant voltage on a net or component pin of one stage
            ctx = f"simulation.stimulus[{i}]"
            stage = st["stage"]
            if stage not in stage_names:
                errs.append(Finding(f"{ctx}: unknown stage {stage!r}",
                                    Check.NODE_STIMULUS_UNKNOWN_STAGE))
                continue
            t = st.get("target", {})
            if t.get("kind") == "net":
                nets = brick_nets.get(stage)
                if nets is not None and t["net"] not in nets:
                    errs.append(Finding(f"{ctx}.target: stage {stage!r} has no connection "
                                        f"{t['net']!r}", Check.NODE_STIMULUS_UNKNOWN_NET))
                key = (stage, "net", t["net"])
            else:
                # a componentPin target may name a pin no connection wires (an open pin),
                # so only the component can be checked here
                comps = brick_comps.get(stage)
                if comps is not None and t["component"] not in comps:
                    errs.append(Finding(f"{ctx}.target: stage {stage!r} has no component "
                                        f"{t['component']!r}",
                                        Check.NODE_STIMULUS_UNKNOWN_COMPONENT))
                key = (stage, "pin", t["component"], t["pin"])
            for k in node_targets.get(key, []):
                if _share_operating_point(all_stimuli[k], st):
                    errs.append(Finding(f"{ctx}.target: also targeted by simulation.stimulus"
                                        f"[{k}]", Check.NODE_STIMULUS_TARGET_TWICE))
            node_targets.setdefault(key, []).append(i)
            check_levels_and_reference(st, st.get("waveform", {}), f"{ctx}.waveform")
            continue
        check_stage_comp(st["stage"], st["component"], "simulation stimulus")
        key = (st["stage"], st["component"], st["signal"])
        for k in switch_targets.get(key, []):
            if _share_operating_point(all_stimuli[k], st):
                errs.append(Finding(f"simulation.stimulus[{i}]: {key[0]}.{key[1]} {key[2]} is also "
                                    f"driven by simulation.stimulus[{k}]",
                                    Check.SWITCH_STIMULUS_TWICE))
        switch_targets.setdefault(key, []).append(i)
        w = st.get("waveform", {})
        ctx = f"simulation.stimulus[{i}].waveform"
        wtype = w.get("type")
        if wtype == "pwm":
            check_levels_and_reference(st, w, ctx)
        elif wtype == "pwmSchedule":
            check_levels_and_reference(st, w, ctx)
            check_pwm_schedule(w, ctx)
            schedules.append((ctx, w))
        elif wtype == "event":
            check_levels_and_reference(st, w, ctx)
            check_event(st, w, ctx)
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

    _check_input_voltage_sign(doc.get("inputs", {}), errs)
    _check_gate_signal_groups(topo, doc, errs, notes)
    return errs, notes


# ---------------------------------------------------------------------------
# inputs: operating-point input sign vs the requirement's
# ---------------------------------------------------------------------------

def _sign(x) -> int:
    return (x > 0) - (x < 0)


def _check_input_voltage_sign(inputs: dict, errs: list) -> None:
    """Every operating point's inputVoltage has the sign of designRequirements.inputVoltage.

    The sign of an input voltage is its polarity w.r.t. the return/GND terminal (TAS
    sign-is-polarity). The schema makes each side non-zero and the requirement bounds
    share one sign; it cannot compare an operating point with the requirement, so that
    comparison lives here. A requirement whose sign is not one value (no bound stated,
    a 0 bound, mixed signs) is reported, never skipped."""
    ops = inputs.get("operatingPoints", [])
    if not ops:
        return
    spec = inputs.get("designRequirements", {}).get("inputVoltage")
    bounds = [spec[k] for k in ("minimum", "nominal", "maximum")
              if isinstance(spec, dict) and k in spec]
    signs = {_sign(v) if isinstance(v, (int, float)) and not isinstance(v, bool) else None
             for v in bounds}
    if len(signs) != 1 or 0 in signs or None in signs:
        errs.append(Finding(f"inputs.designRequirements.inputVoltage {spec!r} has no single "
                            f"non-zero sign to compare the operating points with",
                            Check.INPUT_VOLTAGE_SPEC_SIGN_UNDEFINED))
        return
    want = signs.pop()
    for i, op in enumerate(ops):
        v = op.get("inputVoltage")
        if not isinstance(v, (int, float)) or isinstance(v, bool) or _sign(v) != want:
            errs.append(Finding(f"inputs.operatingPoints[{i}] ({op.get('name')!r}): inputVoltage "
                                f"{v} does not have the sign of inputs.designRequirements."
                                f"inputVoltage {spec!r}", Check.INPUT_VOLTAGE_SIGN_MISMATCH))


# ---------------------------------------------------------------------------
# topology.gateSignalGroups (S3)
# ---------------------------------------------------------------------------

def _is_switch(data) -> bool:
    """True when a brick component's `data` is a gate-controlled semiconductor
    (see SWITCH_SAS_KINDS / SWITCH_CATALOGUES)."""
    if isinstance(data, str):
        return data.split("?", 1)[0].rsplit("/", 1)[-1] in SWITCH_CATALOGUES
    if isinstance(data, dict):
        semi = data.get("semiconductor")
        return isinstance(semi, dict) and any(k in SWITCH_SAS_KINDS for k in semi)
    return False


def _share_operating_point(a: dict, b: dict) -> bool:
    """True when two stimuli apply at one same operating point (operatingPoints absent: all)."""
    if "operatingPoints" not in a or "operatingPoints" not in b:
        return True
    return bool(set(a["operatingPoints"]) & set(b["operatingPoints"]))


def _stimuli_per_operating_point(doc: dict) -> list[tuple]:
    """[(operating point name, the stimuli that apply there)]. A document in which no stimulus
    states operatingPoints has one set of drives for all points: one entry, named None."""
    stimuli = doc.get("simulation", {}).get("stimulus", [])
    if not any("operatingPoints" in st for st in stimuli):
        return [(None, stimuli)]
    return [(op["name"], [st for st in stimuli
                          if "operatingPoints" not in st or op["name"] in st["operatingPoints"]])
            for op in doc.get("inputs", {}).get("operatingPoints", [])]


def _at(name) -> str:
    return "" if name is None else f" at operating point {name!r}"


def _event_edges(st: dict):
    """The edges of an event drive with its own component written as None, so that two switches
    driven by the same events compare equal."""
    def edge(ev):
        if ev.get("kind") == "timed":
            a = ev["after"]
            own = a["component"] == st.get("component")
            return ("timed", None if own else a["component"], a["edge"], ev["delay"])
        return json.dumps(ev, sort_keys=True)
    w = st["waveform"]
    return (w.get("initialState"), edge(w["turnOn"]), edge(w["turnOff"]))


def _followed_member(st: dict, members: list[dict]):
    """The member whose two edges this event drive repeats at once (delay 0), or None."""
    w = st["waveform"]
    if w.get("type") != "event" or w["turnOn"]["kind"] != "timed" or w["turnOff"]["kind"] != "timed":
        return None
    on, off = w["turnOn"], w["turnOff"]
    lead = on["after"]["component"]
    if not (off["after"]["component"] == lead and on["after"]["edge"] == "turnOn"
            and off["after"]["edge"] == "turnOff" and on["delay"] == off["delay"] == 0):
        return None
    return next((m for m in members if m is not st and m["stage"] == st["stage"]
                 and m["component"] == lead
                 and m["waveform"].get("initialState", w["initialState"]) == w["initialState"]), None)


def _group_leaders(drives: list[dict]):
    """The drives whose timing decides the group's: those that repeat no other member. None when
    some members only follow each other, so that nothing says when they switch."""
    leaders = [d for d in drives if _followed_member(d, drives) is None]
    for d in drives:
        for _ in drives:
            lead = _followed_member(d, drives)
            if lead is None:
                break
            d = lead
        else:
            return None
    return leaders


def _drive_timing(st: dict):
    """What must be equal for switches commanded on and off together: the waveform type,
    the signal and every timing field. Levels and reference are left out: the members of
    one set may sit at different potentials (a high-side and a low-side switch)."""
    w = st.get("waveform", {})
    t = w.get("type")
    if t == "pwm":
        # phase and deadTime are optional and the schema gives absence no meaning, so they
        # are compared as stated: stated vs absent is a mismatch, never read as 0 (Alf,
        # 2026-12-07).
        timing = (w.get("frequency"), w.get("dutyCycle"), w.get("phase"), w.get("deadTime"))
    elif t == "pwmSchedule":
        timing = tuple(json.dumps(w.get(k), sort_keys=True) for k in (
            "lineFrequency", "lineReference", "pulsesPerLinePeriod", "phase",
            "pulseAlignment", "interpolation", "schedule", "deadTime"))
    elif t == "constant":
        timing = (w.get("value"),)
    elif t == "event":
        timing = _event_edges(st)
    else:
        timing = (json.dumps(w, sort_keys=True),)
    return (t, st.get("signal"), timing)


def _circular_overlap(start_a: float, len_a: float, start_b: float, len_b: float) -> float:
    """Length of the intersection of two arcs of a circle of circumference 1
    ([start, start + len) taken modulo 1, 0 <= len <= 1)."""
    d = (start_b - start_a) % 1.0
    total = 0.0
    for s in (d, d - 1.0):   # arc b, and arc b shifted one turn back
        lo, hi = max(0.0, s), min(len_a, s + len_b)
        if hi > lo:
            total += hi - lo
    return total


def _check_gate_signal_groups(topo: dict, doc: dict, errs: list, notes: list) -> None:
    groups = topo.get("gateSignalGroups")
    if not groups:
        return
    stages = {s["name"]: s for s in topo.get("stages", [])}
    vc_drives = {(d["stage"], d["component"])
                 for s in stages.values() if s.get("controlImplementation") == "virtual"
                 for d in s.get("drives", [])}
    # 1. members resolve to switch components
    for gi, g in enumerate(groups):
        for mi, m in enumerate(g.get("members", [])):
            ctx = f"topology.gateSignalGroups[{gi}] ({g.get('name')!r}).members[{mi}]"
            stage = stages.get(m["stage"])
            if stage is None:
                errs.append(Finding(f"{ctx}: unknown stage {m['stage']!r}",
                                    Check.GROUP_MEMBER_UNRESOLVED))
                continue
            if "circuit" not in stage:
                errs.append(Finding(f"{ctx}: stage {m['stage']!r} has no circuit, so it holds no "
                                    f"switch", Check.GROUP_MEMBER_UNRESOLVED))
                continue
            brick = _brick_of(stage)
            if brick is None:
                notes.append(f"{ctx}: stage {m['stage']!r} references its brick by URI; "
                             f"component {m['component']!r} not checked as a switch")
                continue
            data = {c["name"]: c.get("data") for c in brick.get("components", [])}
            if m["component"] not in data:
                errs.append(Finding(f"{ctx}: stage {m['stage']!r} has no component "
                                    f"{m['component']!r}", Check.GROUP_MEMBER_UNRESOLVED))
            elif not _is_switch(data[m["component"]]):
                errs.append(Finding(f"{ctx}: component {m['component']!r} of stage "
                                    f"{m['stage']!r} is not a gate-controlled switch "
                                    f"(data {data[m['component']]!r:.120})",
                                    Check.GROUP_MEMBER_NOT_SWITCH))

    # 2. unique group names, a switch in at most one group
    names = [g.get("name") for g in groups]
    for n in sorted(_dups(names), key=repr):
        errs.append(Finding(f"topology.gateSignalGroups: group name {n!r} is used more than once",
                            Check.GROUP_NAME_DUPLICATE))
    owner: dict[tuple, str] = {}
    for g in groups:
        for m in g.get("members", []):
            key = (m["stage"], m["component"])
            if key in owner and owner[key] != g.get("name"):
                errs.append(Finding(f"topology.gateSignalGroups: switch {key[0]}.{key[1]} is in "
                                    f"groups {owner[key]!r} and {g.get('name')!r}",
                                    Check.GROUP_MEMBER_IN_TWO_GROUPS))
            owner.setdefault(key, g.get("name"))

    # 3. complementOf: existing group, not itself, symmetric when stated on both sides
    by_name = {g.get("name"): g for g in groups}
    pairs: set[frozenset] = set()
    for gi, g in enumerate(groups):
        c = g.get("complementOf")
        if c is None:
            continue
        ctx = f"topology.gateSignalGroups[{gi}] ({g.get('name')!r}).complementOf"
        if c == g.get("name"):
            errs.append(Finding(f"{ctx}: a group cannot complement itself", Check.COMPLEMENT_SELF))
        elif c not in by_name:
            errs.append(Finding(f"{ctx}: no group named {c!r}", Check.COMPLEMENT_UNKNOWN_GROUP))
        else:
            back = by_name[c].get("complementOf")
            if back is not None and back != g.get("name"):
                errs.append(Finding(f"{ctx}: names {c!r}, but {c!r} names {back!r}",
                                    Check.COMPLEMENT_ASYMMETRIC))
            else:
                pairs.add(frozenset((g.get("name"), c)))
    partners: dict[str, set] = {}
    for p in pairs:
        a, b = tuple(p)
        partners.setdefault(a, set()).add(b)
        partners.setdefault(b, set()).add(a)
    for n, ps in sorted(partners.items(), key=lambda kv: repr(kv[0])):
        if len(ps) > 1:
            errs.append(Finding(f"topology.gateSignalGroups: group {n!r} is the complement of "
                                f"{sorted(ps)}; groups on at the same instants are one group",
                                Check.COMPLEMENT_NAMED_TWICE))

    # 4./5. drive consistency against simulation.stimulus, at each operating point
    for name, view in _stimuli_per_operating_point(doc):
        # node stimuli (signal voltage) drive no switch: only switch stimuli make a point open-loop
        _check_group_drives(groups, pairs, vc_drives,
                            [st for st in view if st.get("signal") != "voltage"], _at(name),
                            errs, notes)


def _check_group_drives(groups: list, pairs: set, vc_drives: set, stimuli: list, at: str,
                        errs: list, notes: list) -> None:
    """`at` names the operating point in the messages ('' when the drives hold for all)."""
    open_loop = bool(stimuli)
    # group name -> ("stimulus", stimulus dict) | ("virtual", None) | None (undecidable/undriven)
    group_drive: dict[str, tuple | None] = {}
    for gi, g in enumerate(groups):
        gctx = f"topology.gateSignalGroups[{gi}] ({g.get('name')!r}){at}"
        sources = []
        for m in g.get("members", []):
            key = (m["stage"], m["component"])
            sts = [st for st in stimuli if (st.get("stage"), st.get("component")) == key]
            if len(sts) > 1:
                errs.append(Finding(f"{gctx}: switch {key[0]}.{key[1]} has {len(sts)} stimuli",
                                    Check.GROUP_MEMBER_MULTIPLE_STIMULI))
                sources.append(None)
            elif sts:
                sources.append(("stimulus", sts[0]))
            elif key in vc_drives:
                sources.append(("virtual", None))
            else:
                if open_loop:
                    errs.append(Finding(f"{gctx}: switch {key[0]}.{key[1]} has no stimulus and "
                                        f"no virtualControl drive, but the document drives "
                                        f"other switches open loop", Check.GROUP_MEMBER_UNDRIVEN))
                sources.append(None)
        if not sources or any(s is None for s in sources):
            group_drive[g.get("name")] = None
            continue
        kinds = {s[0] for s in sources}
        if kinds == {"virtual"}:
            group_drive[g.get("name")] = ("virtual", None)
            continue
        if kinds != {"stimulus"}:
            errs.append(Finding(f"{gctx}: members mix simulation.stimulus and virtualControl "
                                f"drives", Check.GROUP_DRIVE_MISMATCH))
            group_drive[g.get("name")] = None
            continue
        # a member that repeats another member's edges is on and off with it by construction
        drives = [s[1] for s in sources]
        leaders = _group_leaders(drives)
        if leaders is None:
            errs.append(Finding(f"{gctx}: members only follow each other's edges; none states when "
                                f"it switches", Check.GROUP_DRIVE_MISMATCH))
            group_drive[g.get("name")] = None
            continue
        timings = {_drive_timing(d) for d in leaders}
        if len(timings) > 1:
            errs.append(Finding(f"{gctx}: members are driven with different waveforms "
                                f"(type, signal, frequency, duty, phase, dead time or schedule "
                                f"differ): {sorted(timings, key=repr)}",
                                Check.GROUP_DRIVE_MISMATCH))
            group_drive[g.get("name")] = None
            continue
        group_drive[g.get("name")] = ("stimulus", leaders[0])

    for p in sorted(pairs, key=lambda q: sorted(q)):
        a, b = sorted(p)
        ctx = f"topology.gateSignalGroups: complementary groups {a!r} and {b!r}{at}"
        da, db = group_drive.get(a), group_drive.get(b)
        if da is None or db is None:
            # No usable drive: either an error above says why (open-loop document), or the
            # document has no stimuli and the group no drive (structural only: no timing).
            continue
        if da[0] == "virtual" and db[0] == "virtual":
            continue   # closed loop: TAS states no timing to compare
        if da[0] != db[0]:
            errs.append(Finding(f"{ctx}: one is driven by simulation.stimulus, the other by a "
                                f"virtualControl drive", Check.COMPLEMENT_DRIVE_MISMATCH))
            continue
        if da[1]["waveform"].get("type") == db[1]["waveform"].get("type") == "event":
            members = {g.get("name"): {(m["stage"], m["component"]) for m in g.get("members", [])}
                       for g in groups}
            _check_event_complement(ctx, da[1], db[1], members[a], members[b], errs, notes)
            continue
        _check_complement_timing(ctx, da[1], db[1], errs)


def _check_event_complement(ctx: str, sa: dict, sb: dict, ma: set, mb: set, errs: list,
                            notes: list) -> None:
    """Two event drives never overlap when each turns on a stated time after the other group's
    turn-off. Any other turn-on event is decided by the circuit: noted, not judged."""
    if sa["waveform"]["initialState"] == sb["waveform"]["initialState"] == "on":
        errs.append(Finding(f"{ctx}: both are on at t = 0", Check.COMPLEMENT_OVERLAP))
    for st, other in ((sa, mb), (sb, ma)):
        ev = st["waveform"]["turnOn"]
        if not (ev["kind"] == "timed" and ev["after"]["edge"] == "turnOff"
                and (st["stage"], ev["after"]["component"]) in other):
            notes.append(f"{ctx}: {st['stage']}.{st['component']} does not turn on after the other "
                         f"group's turnOff; the overlap depends on the circuit and is not checked")


def _check_complement_timing(ctx: str, sa: dict, sb: dict, errs: list) -> None:
    wa, wb = sa.get("waveform", {}), sb.get("waveform", {})
    ta, tb = wa.get("type"), wb.get("type")
    if sa.get("signal") != sb.get("signal"):
        errs.append(Finding(f"{ctx}: drive signals differ ({sa.get('signal')!r}, "
                            f"{sb.get('signal')!r})", Check.COMPLEMENT_DRIVE_MISMATCH))
        return
    if ta != tb or ta not in ("pwm", "pwmSchedule"):
        errs.append(Finding(f"{ctx}: waveform types {ta!r} and {tb!r}; a complement needs two pwm, "
                            f"two pwmSchedule or two event drives", Check.COMPLEMENT_DRIVE_MISMATCH))
        return
    if ta == "pwm":
        if wa.get("frequency") != wb.get("frequency"):
            errs.append(Finding(f"{ctx}: frequencies differ ({wa.get('frequency')} Hz, "
                                f"{wb.get('frequency')} Hz)", Check.COMPLEMENT_DRIVE_MISMATCH))
            return
        # The overlap test needs both phases; the schema gives an absent phase no meaning,
        # so it is refused, not read as 0 (Alf, 2026-12-07).
        unstated = [n for n, w in (("first", wa), ("second", wb)) if "phase" not in w]
        if unstated:
            errs.append(Finding(f"{ctx}: pwm phase not stated on the {' and '.join(unstated)} "
                                f"group's drive; a complement's on-intervals cannot be checked "
                                f"without it", Check.COMPLEMENT_PHASE_UNSTATED))
            return
        # On-interval of a pwm drive, in switching periods: [phase/360, phase/360 + dutyCycle).
        # Dead time only shortens an on-interval, so the commanded intervals are compared.
        ov = _circular_overlap(wa["phase"] / 360.0, wa["dutyCycle"],
                               wb["phase"] / 360.0, wb["dutyCycle"])
        if ov > PERIOD_FRACTION_TOLERANCE:
            errs.append(Finding(f"{ctx}: on-intervals overlap by {ov:.6g} of a switching period "
                                f"(duty {wa['dutyCycle']} at phase {wa['phase']} deg, "
                                f"duty {wb['dutyCycle']} at phase {wb['phase']} deg)",
                                Check.COMPLEMENT_OVERLAP))
        return
    # pwmSchedule (S9): periodStart <-> periodEnd with duty 1 - d at the same breakpoints
    aligns = {wa.get("pulseAlignment"), wb.get("pulseAlignment")}
    if "periodCenter" in aligns:
        errs.append(Finding(f"{ctx}: a periodCenter pwmSchedule has no single-pulse complement",
                            Check.COMPLEMENT_PERIOD_CENTER))
        return
    for k in ("lineFrequency", "lineReference", "pulsesPerLinePeriod", "phase", "interpolation"):
        if wa.get(k) != wb.get(k):
            errs.append(Finding(f"{ctx}: pwmSchedule {k} differs ({wa.get(k)!r}, {wb.get(k)!r})",
                                Check.COMPLEMENT_DRIVE_MISMATCH))
            return
    if aligns != {"periodStart", "periodEnd"}:
        errs.append(Finding(f"{ctx}: pulseAlignment {wa.get('pulseAlignment')!r} and "
                            f"{wb.get('pulseAlignment')!r}; the complement of periodStart is "
                            f"periodEnd", Check.COMPLEMENT_SCHEDULE_NOT_INVERSE))
        return
    sa_, sb_ = wa.get("schedule", []), wb.get("schedule", [])
    if [bp.get("linePhase") for bp in sa_] != [bp.get("linePhase") for bp in sb_]:
        errs.append(Finding(f"{ctx}: schedules have different breakpoint linePhase values",
                            Check.COMPLEMENT_SCHEDULE_NOT_INVERSE))
        return
    for k, (pa, pb) in enumerate(zip(sa_, sb_)):
        if abs(pa["dutyCycle"] + pb["dutyCycle"] - 1.0) > PERIOD_FRACTION_TOLERANCE:
            errs.append(Finding(f"{ctx}: schedule[{k}] duties {pa['dutyCycle']} and "
                                f"{pb['dutyCycle']} do not sum to 1",
                                Check.COMPLEMENT_SCHEDULE_NOT_INVERSE))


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
