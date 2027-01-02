"""Ingest gate (scripts/ingest_gate.py) on the fields of SAS d07260a (optocouplers with a
supply pin, BV_CEO) and CTAS e658995 (dead time and current limit per setting, brown-in
level, trip as a pin current, enable per output, PFM limit).

  * rule 5: 8 optocoupler and 10 controller unit bounds. Each passes the value the maker
    prints and refuses the slip it is there for, by its own key.
  * rule 12: the three ControllerFactRule codes.

and the same records through the built Blade Runner binding. Refusals are compared by rule
and field key, findings by code and severity, never by message text.

The records are the schema repos' own examples, read from the sibling checkouts
(REPO.parent, as in test_schemas.py). A field no example prints gets its printed value in
PRINTED, with the sheet it comes from.
"""
import copy
import json
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "scripts"))
import ingest_gate as g  # noqa: E402

BUILD = REPO / "validator" / "build"
if BUILD.exists():
    sys.path.insert(0, str(BUILD))

FODM453 = "39_optocoupler_photodiode_transistor_fodm453.json"
HCPL0701 = "40_optocoupler_split_darlington_hcpl0701.json"
MCT62 = "41_optocoupler_breakdown_voltage_mct62.json"
NCP51820 = "ncp51820-dead-time-by-resistor.json"
FSB117H = "fsb117h-pin-set-current-limit.json"
NCP1618A = "ncp1618a-sense-current-ocp.json"
NCV8152 = "ncv8152-dual-output-ldo.json"
FAN5904_1V = "fan5904uc00x-pfm-below-1v.json"
FAN5904_ALL = "fan5904uc01x-pfm-at-all-outputs.json"
OPTOS = (FODM453, HCPL0701, MCT62)
CONTROLLERS = (NCP51820, FSB117H, NCP1618A, NCV8152, FAN5904_1V, FAN5904_ALL)


def body(name):
    """The unwrapped record of an example, as the gate sees it."""
    if name in OPTOS:
        return json.loads((REPO.parent / "SAS" / "examples" / name).read_text())["optocoupler"]
    return json.loads((REPO.parent / "CTAS" / "examples" / name).read_text())["controller"]


def sheet(b):
    return b["manufacturerInfo"]["datasheetInfo"]


def fields_of(name):
    return g.CATALOGUES["optocouplers.ndjson" if name in OPTOS else "controllers.ndjson"].fields


def refusing(name, b):
    """Keys of the fields whose rule-5 bound or sign refuses the record."""
    return sorted(f.key for f in fields_of(name) if g.check_units(b, [f]))


# key: (record, bound, factor of the unit slip the bound is there for, sign is checked)
EXPECTED = {
    "collectorEmitterBreakdownVoltage": (MCT62, 1e4, 1000, True),
    "collectorEmitterBreakdownVoltageIc": (MCT62, 1e-2, 1000, True),
    "supplyVoltageMax": (FODM453, 1e2, 1000, True),
    "outputVoltageMax": (FODM453, 1e2, 1000, True),
    "currentTransferRatioSupplyVoltage": (FODM453, 1e2, 1000, True),
    "propagationDelayHighToLow": (FODM453, 1e-3, 1e6, True),
    "propagationDelayLowToHigh": (FODM453, 1e-3, 1e6, True),
    "propagationDelayForwardCurrent": (FODM453, 1e-1, 1000, True),
    "deadTimePoint": (NCP51820, 1e-3, 1e6, True),
    "deadTimePointResistance": (NCP51820, 1e7, 1000, True),
    "deadTimePointVoltage": (NCP51820, 1e2, 1000, False),
    "currentLimitSettingResistance": (FSB117H, 1e7, 1000, True),
    "currentLimitSettingVoltage": (FSB117H, 1e2, 1000, False),
    "restartThreshold": (FSB117H, 1e3, 1000, True),
    "senseCurrentThreshold": (NCP1618A, 1e-2, 1000, True),
    "outputEnableStart": (NCV8152, 1e2, 1000, True),
    "outputEnableStop": (NCV8152, 1e2, 1000, True),
    "lightLoadModeOutputVoltage": (FAN5904_1V, 5e2, 1000, True),
}


def record_printing(key):
    """A record that states the field. Two fields have no example: the setting of an
    existing row is replaced by the other kind of setting (synthetic)."""
    name = EXPECTED[key][0]
    b = body(name)
    el = sheet(b)["electrical"]
    if key == "deadTimePointVoltage":
        el["gateDrive"]["deadTimePoints"][0]["setting"] = {
            "kind": "pinVoltage", "pin": "DT", "voltage": 1.5}
    if key == "currentLimitSettingResistance":
        el["integratedPowerStage"]["switches"][0]["currentLimits"][0]["conditions"]["setting"] = {
            "kind": "resistance", "pin": "IPK", "resistance": 30000.0}
    return b


def scale(node, segs, factor):
    """Multiply every number at the field path; how many were changed."""
    if segs[0] == "*":
        return sum(scale(x, segs[1:], factor) if segs[1:] else 0 for x in node)
    if not isinstance(node, dict) or segs[0] not in node:
        return 0
    if segs[1:]:
        return scale(node[segs[0]], segs[1:], factor)
    leaf = node[segs[0]]
    if isinstance(leaf, dict):
        for end in leaf:
            leaf[end] *= factor
        return len(leaf)
    node[segs[0]] = leaf * factor
    return 1


def field(key):
    found = [f for f in fields_of(EXPECTED[key][0]) if f.key == key]
    assert len(found) == 1, key
    return found[0]


# ---------------------------------------------------------------------------- rule 5

@pytest.mark.parametrize("name", OPTOS + CONTROLLERS)
def test_the_real_examples_have_no_refusal(name):
    b = body(name)
    assert refusing(name, b) == []
    if name in CONTROLLERS:
        assert g.check_controller_facts(b) == []


@pytest.mark.parametrize("key", sorted(EXPECTED))
def test_field_is_declared_as_reviewed(key):
    _name, bound, _factor, positive = EXPECTED[key]
    f = field(key)
    assert (f.bound, f.positive, f.batch) == (bound, positive, False)
    signed = g.negative_linear_regulator if key.startswith("outputEnable") else None
    assert f.signed_when is signed


@pytest.mark.parametrize("key", sorted(EXPECTED))
def test_printed_value_passes_and_the_unit_slip_is_refused_by_its_own_key(key):
    name, _bound, factor, _positive = EXPECTED[key]
    b = record_printing(key)
    assert refusing(name, b) == []
    assert scale(b, field(key).segs, factor) > 0
    assert refusing(name, b) == [key]
    assert {r.rule for r in g.check_units(b, [field(key)])} == {5}


@pytest.mark.parametrize("key", sorted(EXPECTED))
def test_a_negative_value_is_refused_where_the_sign_is_fixed(key):
    name, _bound, _factor, positive = EXPECTED[key]
    b = record_printing(key)
    assert scale(b, field(key).segs, -1) > 0
    assert refusing(name, b) == ([key] if positive else [])


def test_the_enable_of_a_negative_regulator_may_be_negative():
    b = body(NCV8152)
    el = sheet(b)["electrical"]
    for o in el["linearRegulator"]["outputs"]:
        o["enable"]["startThreshold"] = {"maximum": -1.2}
    assert refusing(NCV8152, b) == ["outputEnableStart"]
    el["supplyVoltage"] = {"minimum": -5.25, "maximum": -1.9}
    el["supplyVoltageAbsoluteMax"] = -6.0
    assert "outputEnableStart" not in refusing(NCV8152, b)


# --------------------------------------------------------------------------- rule 12

R = g.ControllerFactRule


def facts(b):
    return [r.rule for r in g.check_controller_facts(b)]


def gate_rules(b):
    gate = g.IngestGate("controllers.ndjson", validate=False)
    return [r.rule for r in gate.offer({"controller": b})]


def dead_times(b):
    return sheet(b)["electrical"]["gateDrive"]["deadTimePoints"]


def limits(b):
    return sheet(b)["electrical"]["integratedPowerStage"]["switches"][0]["currentLimits"]


def outputs(b):
    return sheet(b)["electrical"]["linearRegulator"]["outputs"]


def sense(b):
    return next(p for p in sheet(b)["protections"] if "senseCurrent" in p)["senseCurrent"]


def test_rule_12_codes_are_fixed():
    assert {r.name: r.value for r in R} == {
        "PIN_NOT_IN_PINS": "12-pin-not-in-pins",
        "SETTING_TWICE": "12-setting-twice",
        "ENABLE_SHARED": "12-enable-shared"}


@pytest.mark.parametrize("name, holder", [
    (NCP51820, lambda b: dead_times(b)[1]["setting"]),
    (FSB117H, lambda b: limits(b)[1]["conditions"]["setting"]),
    (NCV8152, lambda b: outputs(b)[1]["enable"]),
    (NCP1618A, sense),
], ids=["dead-time", "current-limit", "output-enable", "sense-current"])
def test_a_pin_the_part_does_not_have_is_refused(name, holder):
    b = body(name)
    assert facts(b) == []
    holder(b)["pin"] = "NOPIN"
    assert facts(b) == [R.PIN_NOT_IN_PINS]


def test_a_dead_time_setting_stated_twice_is_refused():
    b = body(NCP51820)
    dead_times(b)[1]["setting"] = copy.deepcopy(dead_times(b)[0]["setting"])
    dead_times(b)[1]["setting"]["resistance"] = 30000     # the integer spelling of 30000.0
    assert facts(b) == [R.SETTING_TWICE]


def test_a_current_limit_setting_is_stated_once_per_kind():
    b = body(FSB117H)
    limits(b)[1]["conditions"] = copy.deepcopy(limits(b)[0]["conditions"])
    assert facts(b) == [R.SETTING_TWICE]
    limits(b)[1]["kind"] = "valley"                       # another limit at the same setting
    assert facts(b) == []


def test_an_enable_pin_belongs_to_one_output():
    b = body(NCV8152)
    outputs(b)[1]["enable"]["pin"] = outputs(b)[0]["enable"]["pin"]
    assert facts(b) == [R.ENABLE_SHARED]


def test_an_output_enable_is_not_the_enable_of_the_whole_part():
    b = body(NCV8152)
    sheet(b)["electrical"]["enable"] = copy.deepcopy(outputs(b)[0]["enable"])
    assert facts(b) == [R.ENABLE_SHARED]


def test_the_gate_applies_rule_12_to_controllers():
    b = body(NCP51820)
    dead_times(b)[1]["setting"]["pin"] = "NOPIN"
    assert R.PIN_NOT_IN_PINS in gate_rules(b)
    assert R.PIN_NOT_IN_PINS not in gate_rules(body(NCP51820))


# ------------------------------------------------------------------------ Blade Runner

@pytest.fixture(scope="module")
def tv():
    return pytest.importorskip(
        "tas_validator",
        reason=f"build the module first (see TAS/validator/BUILD.md); looked in {BUILD}")


def wrapped(name):
    b = body(name)
    return {"semiconductor": {"optocoupler": b}} if name in OPTOS else {"controller": b}


@pytest.mark.parametrize("name", OPTOS + CONTROLLERS)
def test_blade_runner_has_no_finding_on_a_real_record(tv, name):
    v = tv.validate(wrapped(name))
    assert v.valid
    assert [(f.code, str(f.severity)) for f in v.findings] == []


def test_blade_runner_fires_through_the_binding(tv):
    rec = wrapped(FODM453)
    sheet(rec["semiconductor"]["optocoupler"])["electrical"]["currentTransferRatioVce"] = 40
    v = tv.validate(rec)
    assert [(f.code, f.severity) for f in v.findings] == [
        ("OPT_TEST_ABOVE_RATING", tv.Severity.Impossible)]
    rec = wrapped(NCP1618A)
    next(p for p in sheet(rec["controller"])["protections"]
         if "restartThreshold" in p)["threshold"]["maximum"] = 125.0  # brown-in maximum 119 V
    v = tv.validate(rec)
    assert [(f.code, f.severity) for f in v.findings] == [
        ("CTL_RESTART_ORDER", tv.Severity.Impossible)]
