"""Validation tests for the TAS v2 schemas.

Run with:   pytest tests/
or:         python -m pytest tests/test_schemas.py -v

Covers:
  * every schema parses and passes Draft 2020-12 meta-validation
  * cross-document $refs resolve
  * a real example doc (examples/v2/*.json) validates
  * negative cases for each role-conditional rule:
      - control stage with inputPort/outputPorts (forbidden)
      - power-chain stage without inputPort/outputPorts (required)
      - opPoint with both / neither outputCurrent and outputPower
      - non-isolation stage with multiple outputPorts (only switchingCell may, S2)
      - gateSignalGroups (S3), loss breakdown / lossNotComputable /
        controlVariables (S4), portBinding.returnPort (S5)
      - coupling missing couplingCoefficient
      - coupling endpoint with pin (forbidden)
      - wire/externalPort with couplingCoefficient (forbidden)
      - externalPort without direction (required)
      - simulator-agnostic analysis with unknown type / missing required field
      - dimensionWithTolerance with no fields
"""

import copy
import json
from pathlib import Path

import pytest
from jsonschema import Draft202012Validator
from referencing import Registry, Resource
from referencing.jsonschema import DRAFT202012

REPO = Path(__file__).resolve().parents[1]
SCHEMA_DIR = REPO / "schemas"
CIAS_SCHEMA_DIR = REPO.parent / "CIAS" / "schemas"
PEAS_SCHEMA_DIR = REPO.parent / "PEAS" / "schemas"
EXAMPLES_DIR = REPO / "examples"

TAS_SCHEMA_NAMES = ["TAS", "inputs", "outputs", "utils", "topology"]
CIAS_SCHEMA_NAMES = ["CIAS"]
# peas.json's oneOf reaches every component family; all siblings must be loadable
# so TAS documents with inline PEAS component data validate against the REAL seam.
SIBLING_REPOS = ["MAS", "CAS", "SAS", "RAS", "CTAS", "CONAS", "AAS", "TDAS", "EMAS", "TMAS", "FAS", "RFAS", "COAS"]


# ---------------------------------------------------------------------------
# Fixtures
# ---------------------------------------------------------------------------

@pytest.fixture(scope="session")
def schemas():
    """Load TAS, CIAS and PEAS schemas by $id."""
    out = {}
    for name in TAS_SCHEMA_NAMES:
        s = json.loads((SCHEMA_DIR / f"{name}.json").read_text())
        out[s["$id"]] = s
    for name in CIAS_SCHEMA_NAMES:
        s = json.loads((CIAS_SCHEMA_DIR / f"{name}.json").read_text())
        out[s["$id"]] = s
    for path in PEAS_SCHEMA_DIR.rglob("*.json"):
        s = json.loads(path.read_text())
        out[s["$id"]] = s
    for repo in SIBLING_REPOS:
        sdir = REPO.parent / repo / "schemas"
        assert sdir.is_dir(), f"sibling repo {repo} missing — the PSMA workspace layout is required"
        for path in sdir.rglob("*.json"):
            s = json.loads(path.read_text())
            if "$id" in s:
                out[s["$id"]] = s
    return out


@pytest.fixture(scope="session")
def registry(schemas):
    """Registry with TAS + CIAS + PEAS schemas."""
    resources = [
        (sid, Resource(contents=s, specification=DRAFT202012))
        for sid, s in schemas.items()
    ]
    return Registry().with_resources(resources)


@pytest.fixture(scope="session")
def tas_validator(schemas, registry):
    return Draft202012Validator(
        schemas["https://psma.com/tas/TAS.json"],
        registry=registry,
    )


@pytest.fixture
def flyback_doc():
    """Fresh deep-copy of the canonical positive example for each test."""
    return json.loads((EXAMPLES_DIR / "01_flyback_48v_to_12v.json").read_text())


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def assert_valid(validator, doc):
    errs = sorted(validator.iter_errors(doc), key=lambda e: e.path)
    assert not errs, "expected valid, got errors:\n" + "\n".join(
        f"  - {e.message} @ {list(e.absolute_path)}" for e in errs
    )


def assert_invalid(validator, doc, *, contains=None):
    errs = list(validator.iter_errors(doc))
    assert errs, "expected invalid, got no errors"
    if contains:
        joined = " | ".join(e.message for e in errs)
        assert contains in joined, f"expected error containing {contains!r}, got: {joined}"


# ---------------------------------------------------------------------------
# PEAS seam (H14 regression: TAS validates against the REAL peas.json, no stub)
# ---------------------------------------------------------------------------

def test_inline_peas_component_validates(tas_validator, flyback_doc):
    """A component whose data is an inline PEAS document must validate through
    the real peas.json oneOf (this used to be stubbed with {"type": "object"})."""
    inline_resistor = {
        "inputs": {"designRequirements": {
            "deviceType": "resistor",
            "resistance": {"nominal": 0.01},
            "powerRating": 1.0,
        }},
        "resistor": {"manufacturerInfo": {
            "name": "Vishay",
            "datasheetInfo": {
                "part": {"partNumber": "WSK2512R0100FEA", "technology": "currentSenseShunt", "case": "2512"},
                "electrical": {"resistance": {"nominal": 0.01}, "tolerance": 0.01, "powerRating": 1.0},
            },
        }},
    }
    stage = flyback_doc["topology"]["stages"][0]
    circuit = stage["circuit"]
    circuit["components"].append({"name": "Rsense", "data": inline_resistor})
    circuit["connections"][0]["endpoints"].append({"component": "Rsense", "pin": "1"})
    assert_valid(tas_validator, flyback_doc)


def test_inline_peas_component_junk_rejected(tas_validator, flyback_doc):
    """The real PEAS seam must reject an inline component with a junk root key
    (the old stub accepted anything object-shaped)."""
    stage = flyback_doc["topology"]["stages"][0]
    stage["circuit"]["components"].append({
        "name": "Rbogus",
        "data": {"inputs": {"designRequirements": {}}, "junkDiscriminator": {}},
    })
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# Schema-level tests
# ---------------------------------------------------------------------------

@pytest.mark.parametrize("name", TAS_SCHEMA_NAMES)
def test_tas_schema_parses(name):
    json.loads((SCHEMA_DIR / f"{name}.json").read_text())


@pytest.mark.parametrize("name", CIAS_SCHEMA_NAMES)
def test_cias_schema_parses(name):
    json.loads((CIAS_SCHEMA_DIR / f"{name}.json").read_text())


@pytest.mark.parametrize("name", TAS_SCHEMA_NAMES)
def test_tas_schema_meta_valid(schemas, name):
    sid = f"https://psma.com/tas/{name}.json"
    Draft202012Validator.check_schema(schemas[sid])


@pytest.mark.parametrize("name", CIAS_SCHEMA_NAMES)
def test_cias_schema_meta_valid(schemas, name):
    sid = f"https://psma.com/cias/{name}.json"
    Draft202012Validator.check_schema(schemas[sid])


# ---------------------------------------------------------------------------
# Positive: the canonical example doc validates
# ---------------------------------------------------------------------------

def test_flyback_example_validates(tas_validator, flyback_doc):
    assert_valid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# inputs.json
# ---------------------------------------------------------------------------

def test_oppoint_output_must_have_exactly_one_of_current_or_power(tas_validator, flyback_doc):
    out = flyback_doc["inputs"]["operatingPoints"][0]["outputs"][0]

    # both → invalid
    out["current"] = 2.0
    assert_invalid(tas_validator, flyback_doc)

    # neither → invalid
    del out["current"]
    del out["power"]
    assert_invalid(tas_validator, flyback_doc)

    # current only → valid
    out["current"] = 2.0
    assert_valid(tas_validator, flyback_doc)


def test_efficiency_out_of_range(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["efficiency"] = 1.5
    assert_invalid(tas_validator, flyback_doc)
    flyback_doc["inputs"]["designRequirements"]["efficiency"] = 0.0
    assert_invalid(tas_validator, flyback_doc)


def test_switching_frequency_optional(tas_validator, flyback_doc):
    del flyback_doc["inputs"]["designRequirements"]["switchingFrequency"]
    assert_valid(tas_validator, flyback_doc)


def test_dimension_with_tolerance_requires_at_least_one_field(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["switchingFrequency"] = {}
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# topology.json — stage variants (oneOf: power / isolation / virtual+physical control)
# ---------------------------------------------------------------------------

def _ctrl(flyback_doc):
    return next(s for s in flyback_doc["topology"]["stages"] if s["role"] == "control")


def test_virtual_control_is_logical(tas_validator, flyback_doc):
    # the flyback controller is a virtualControl: senses/drives, no circuit, no ports
    ctrl = _ctrl(flyback_doc)
    assert ctrl["controlImplementation"] == "virtual"
    assert "circuit" not in ctrl
    assert_valid(tas_validator, flyback_doc)


def test_virtual_control_cannot_have_circuit(tas_validator, flyback_doc):
    ctrl = _ctrl(flyback_doc)
    ctrl["circuit"] = {"name": "x", "ports": [], "components": [], "connections": []}
    assert_invalid(tas_validator, flyback_doc)


def test_virtual_control_cannot_have_input_port(tas_validator, flyback_doc):
    ctrl = _ctrl(flyback_doc)
    ctrl["inputPort"] = {"port": "x", "type": "dcBus"}
    assert_invalid(tas_validator, flyback_doc)


def test_virtual_control_requires_senses_and_drives(tas_validator, flyback_doc):
    ctrl = _ctrl(flyback_doc)
    del ctrl["senses"]
    assert_invalid(tas_validator, flyback_doc)


def test_virtual_control_may_reference_a_model(tas_validator, flyback_doc):
    ctrl = _ctrl(flyback_doc)
    ctrl["model"] = "type3-compensator"
    assert_valid(tas_validator, flyback_doc)


def test_physical_control_valid(tas_validator, flyback_doc):
    # swap the virtual controller for a physical one: a real brick, ports typed 'control'
    stages = flyback_doc["topology"]["stages"]
    idx = next(i for i, s in enumerate(stages) if s["role"] == "control")
    stages[idx] = {
        "name": "controller", "role": "control", "controlImplementation": "physical",
        "circuit": {
            "name": "uc-controller",
            "ports": [{"name": "fb"}, {"name": "gate"}],
            "components": [{"name": "U1", "data": "TAS/data/controllers.ndjson?partNumber=UCC28C44"}],
            "connections": [
                {"name": "f", "endpoints": [{"component": "U1", "pin": "FB"}, {"port": "fb"}]},
                {"name": "g", "endpoints": [{"component": "U1", "pin": "OUT"}, {"port": "gate"}]},
            ],
        },
        "ports": [
            {"port": "fb", "type": "control"},
            {"port": "gate", "type": "control"},
        ],
    }
    # wire the controller gate to the switch's exposed gate port
    flyback_doc["topology"]["interStageConnections"].append({
        "name": "gate_drive", "kind": "wire",
        "endpoints": [{"stage": "controller", "port": "gate"}, {"stage": "inverter", "port": "gate"}],
    })
    assert_valid(tas_validator, flyback_doc)


def test_physical_control_cannot_have_drives(tas_validator, flyback_doc):
    stages = flyback_doc["topology"]["stages"]
    idx = next(i for i, s in enumerate(stages) if s["role"] == "control")
    stages[idx] = {
        "name": "controller", "role": "control", "controlImplementation": "physical",
        "circuit": {"name": "c", "ports": [{"name": "g"}],
                    "components": [{"name": "U1", "data": "x"}],
                    "connections": [{"name": "n", "endpoints": [{"component": "U1", "pin": "O"}, {"port": "g"}]}]},
        "ports": [{"port": "g", "type": "control"}],
        "drives": [{"stage": "inverter", "component": "Q1", "signal": "gate"}],
    }
    assert_invalid(tas_validator, flyback_doc)


def test_unknown_control_implementation_rejected(tas_validator, flyback_doc):
    _ctrl(flyback_doc)["controlImplementation"] = "telepathic"
    assert_invalid(tas_validator, flyback_doc)


def test_power_stage_must_have_input_and_output_ports(tas_validator, flyback_doc):
    inv = flyback_doc["topology"]["stages"][0]
    assert inv["role"] == "inverter"
    del inv["inputPort"]
    assert_invalid(tas_validator, flyback_doc)


def test_power_stage_cannot_have_senses(tas_validator, flyback_doc):
    inv = flyback_doc["topology"]["stages"][0]
    inv["senses"] = [{"net": "Vout", "signal": "voltage"}]
    assert_invalid(tas_validator, flyback_doc)


def test_power_stage_cannot_have_multiple_outputs(tas_validator, flyback_doc):
    # Power stages do not fan out, except as S2 allows: outputPorts is legal on a
    # powerStage only for role switchingCell (non-isolated multi-output cell), and
    # never together with outputPort. An inverter with outputPorts is rejected.
    inv = flyback_doc["topology"]["stages"][0]
    assert inv["role"] == "inverter"
    both = copy.deepcopy(flyback_doc)
    inv["outputPorts"] = [inv["outputPort"], {"port": "extra", "type": "hfAc"}]
    del inv["outputPort"]
    assert_invalid(tas_validator, flyback_doc)
    # outputPort and outputPorts together → invalid (even for switchingCell)
    cell = both["topology"]["stages"][0]
    cell["role"] = "switchingCell"
    cell["outputPorts"] = [{"port": "o1", "type": "dcOutput"}, {"port": "o2", "type": "dcOutput"}]
    assert_invalid(tas_validator, both)


# --- S2: multi-output switching cell (powerStage.outputPorts, switchingCell only) ---

def _as_switching_cell(flyback_doc):
    st = flyback_doc["topology"]["stages"][0]
    st["role"] = "switchingCell"
    return st


def test_switching_cell_two_outputs_valid(tas_validator, flyback_doc):
    st = _as_switching_cell(flyback_doc)
    del st["outputPort"]
    st["outputPorts"] = [{"port": "o1", "type": "dcOutput"}, {"port": "o2", "type": "dcOutput"}]
    assert_valid(tas_validator, flyback_doc)


def test_power_stage_both_output_port_and_output_ports_rejected(tas_validator, flyback_doc):
    st = _as_switching_cell(flyback_doc)
    st["outputPorts"] = [{"port": "o1", "type": "dcOutput"}, {"port": "o2", "type": "dcOutput"}]
    assert_invalid(tas_validator, flyback_doc)


def test_power_stage_neither_output_port_nor_output_ports_rejected(tas_validator, flyback_doc):
    st = _as_switching_cell(flyback_doc)
    del st["outputPort"]
    assert_invalid(tas_validator, flyback_doc)


def test_output_ports_on_output_filter_rejected(tas_validator, flyback_doc):
    filt = next(s for s in flyback_doc["topology"]["stages"] if s["role"] == "outputFilter")
    filt["outputPorts"] = [filt.pop("outputPort"), {"port": "out2", "type": "dcOutput"}]
    assert_invalid(tas_validator, flyback_doc)


def test_switching_cell_one_item_output_ports_rejected(tas_validator, flyback_doc):
    st = _as_switching_cell(flyback_doc)
    st["outputPorts"] = [st.pop("outputPort")]
    assert_invalid(tas_validator, flyback_doc)


# --- S3: gate-signal groups ---

def test_gate_signal_groups_with_complement_valid(tas_validator, flyback_doc):
    flyback_doc["topology"]["gateSignalGroups"] = [
        {"name": "S1", "members": [{"stage": "inverter", "component": "Q1"}]},
        {"name": "S1bar", "members": [{"stage": "inverter", "component": "Q2"}], "complementOf": "S1"},
    ]
    assert_valid(tas_validator, flyback_doc)


def test_gate_signal_group_unknown_field_rejected(tas_validator, flyback_doc):
    flyback_doc["topology"]["gateSignalGroups"] = [
        {"name": "S1", "members": [{"stage": "inverter", "component": "Q1"}], "dutyCycle": 0.4},
    ]
    assert_invalid(tas_validator, flyback_doc)


def test_gate_signal_group_empty_members_rejected(tas_validator, flyback_doc):
    flyback_doc["topology"]["gateSignalGroups"] = [{"name": "S1", "members": []}]
    assert_invalid(tas_validator, flyback_doc)


def test_gate_signal_group_switch_ref_needs_stage(tas_validator, flyback_doc):
    flyback_doc["topology"]["gateSignalGroups"] = [{"name": "S1", "members": [{"component": "Q1"}]}]
    assert_invalid(tas_validator, flyback_doc)


# --- S5: return terminal on a port binding ---

def test_port_binding_return_port_accepted(tas_validator, flyback_doc):
    filt = next(s for s in flyback_doc["topology"]["stages"] if s["role"] == "outputFilter")
    filt["outputPort"]["returnPort"] = "out_n"
    assert_valid(tas_validator, flyback_doc)


def test_port_binding_empty_return_port_rejected(tas_validator, flyback_doc):
    filt = next(s for s in flyback_doc["topology"]["stages"] if s["role"] == "outputFilter")
    filt["outputPort"]["returnPort"] = ""
    assert_invalid(tas_validator, flyback_doc)


def test_isolation_can_have_multiple_output_ports(tas_validator, flyback_doc):
    iso = next(s for s in flyback_doc["topology"]["stages"] if s["role"] == "isolation")
    iso["outputPorts"].append({"port": "sec2", "type": "hfAc"})
    assert_valid(tas_validator, flyback_doc)


def test_unknown_stage_role_rejected(tas_validator, flyback_doc):
    flyback_doc["topology"]["stages"][0]["role"] = "magicStage"
    assert_invalid(tas_validator, flyback_doc)


def test_unknown_port_type_rejected(tas_validator, flyback_doc):
    flyback_doc["topology"]["stages"][0]["inputPort"]["type"] = "hyperspaceDc"
    assert_invalid(tas_validator, flyback_doc)


def test_phase_count_must_be_at_least_one(tas_validator, flyback_doc):
    flyback_doc["topology"]["stages"][0]["phaseCount"] = 0
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# CIAS.json (via a stage's brick) — connection / endpoint rules
# ---------------------------------------------------------------------------

def _add_conn(flyback_doc, conn):
    flyback_doc["topology"]["stages"][0]["circuit"]["connections"].append(conn)


def test_connection_needs_at_least_two_endpoints(tas_validator, flyback_doc):
    _add_conn(flyback_doc, {"name": "dangling", "endpoints": [{"component": "Q1", "pin": "G"}]})
    assert_invalid(tas_validator, flyback_doc)


def test_wire_endpoint_must_be_pin_or_port(tas_validator, flyback_doc):
    # a bare {component} endpoint matches neither pinEndpoint nor portEndpoint
    _add_conn(flyback_doc, {
        "name": "net_bad",
        "endpoints": [{"component": "Q1"}, {"component": "C_in"}],
    })
    assert_invalid(tas_validator, flyback_doc)


def test_wire_endpoint_may_expose_a_port(tas_validator, flyback_doc):
    # a portEndpoint is a valid endpoint (it exposes the net at a brick terminal)
    _add_conn(flyback_doc, {
        "name": "extra_net",
        "endpoints": [{"component": "C_in", "pin": "1"}, {"port": "sw"}],
    })
    assert_valid(tas_validator, flyback_doc)


def test_connection_rejects_unknown_field(tas_validator, flyback_doc):
    # coupling is gone: a couplingCoefficient (or any extra key) is rejected
    _add_conn(flyback_doc, {
        "name": "net_bad", "couplingCoefficient": 0.5,
        "endpoints": [{"component": "Q1", "pin": "D"}, {"component": "C_in", "pin": "1"}],
    })
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# topology.json — inter-stage connection variants (stage-qualified endpoints)
# ---------------------------------------------------------------------------

def test_external_net_requires_direction(tas_validator, flyback_doc):
    flyback_doc["topology"]["interStageConnections"].append({
        "name": "EN", "kind": "externalPort",
        "endpoints": [{"stage": "inverter", "port": "dc+"}],
    })
    assert_invalid(tas_validator, flyback_doc)


def test_internal_net_cannot_have_direction(tas_validator, flyback_doc):
    flyback_doc["topology"]["interStageConnections"].append({
        "name": "bad", "kind": "wire", "direction": "input",
        "endpoints": [{"stage": "inverter", "port": "sw"}, {"stage": "transformer", "port": "pri"}],
    })
    assert_invalid(tas_validator, flyback_doc)


def test_inter_stage_endpoint_must_be_stage_qualified(tas_validator, flyback_doc):
    # a brick-local {component, pin} endpoint is rejected at the inter-stage scope
    flyback_doc["topology"]["interStageConnections"].append({
        "name": "bad", "kind": "wire",
        "endpoints": [{"component": "Q1", "pin": "D"}, {"component": "C_in", "pin": "1"}],
    })
    assert_invalid(tas_validator, flyback_doc)


def test_inter_stage_coupling_kind_rejected(tas_validator, flyback_doc):
    # coupling is no longer a valid inter-stage kind (coupling lives inside a PEAS part)
    flyback_doc["topology"]["interStageConnections"].append({
        "name": "K_cross", "kind": "coupling", "couplingCoefficient": 0.5,
        "endpoints": [{"stage": "inverter", "component": "Q1"}, {"stage": "transformer", "component": "T1"}],
    })
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# TAS.json — simulator-agnostic simulation block
# ---------------------------------------------------------------------------

def test_simulation_block_valid(tas_validator, flyback_doc):
    flyback_doc["simulation"] = {
        "analyses": [
            {"type": "transient", "stopTime": 0.01, "maximumTimeStep": 1e-6},
            {"type": "ac", "sweep": "decade", "startFrequency": 1, "stopFrequency": 1e6, "pointsPerInterval": 50},
        ],
        "models": [
            {"name": "Q1_model", "format": "spice-subcircuit", "definition": ".subckt Q1 d g s\n.ends"},
        ],
        "overrides": [
            {"stage": "inverter", "component": "Q1", "model": "Q1_model", "parameters": [{"name": "Rds_on", "value": 0.032}]},
        ],
    }
    assert_valid(tas_validator, flyback_doc)


def test_analysis_requires_known_type(tas_validator, flyback_doc):
    # An analysis with an unknown type matches none of the oneOf variants.
    flyback_doc["simulation"] = {"analyses": [{"type": "montecarlo"}]}
    assert_invalid(tas_validator, flyback_doc)


def test_transient_requires_stop_time(tas_validator, flyback_doc):
    flyback_doc["simulation"] = {"analyses": [{"type": "transient", "maximumTimeStep": 1e-6}]}
    assert_invalid(tas_validator, flyback_doc)


def test_simulation_model_format_enum(tas_validator, flyback_doc):
    flyback_doc["simulation"] = {
        "models": [{"name": "x", "format": "macromodel", "definition": "..."}]
    }
    assert_invalid(tas_validator, flyback_doc)


# --- pwm stimulus: stated levels + reference (proposal pwm-stimulus-relative-to-a-pin) ---

def _pwm(flyback_doc):
    return flyback_doc["simulation"]["stimulus"][0]["waveform"]


def test_pwm_stimulus_states_levels_and_reference(tas_validator, flyback_doc):
    assert _pwm(flyback_doc)["reference"] == {"kind": "ground"}
    assert_valid(tas_validator, flyback_doc)


@pytest.mark.parametrize("ref", [
    {"kind": "ground"},
    {"kind": "node", "node": "rect_out"},
    {"kind": "node", "node": "inverter.N_Q1_1"},
    {"kind": "componentPin", "component": "Q1", "pin": "source"},
])
def test_pwm_reference_kinds_valid(tas_validator, flyback_doc, ref):
    w = _pwm(flyback_doc)
    w["reference"] = ref
    w["onLevel"], w["offLevel"] = -8.0, 0.0   # active-low, e.g. a P-channel FET
    assert_valid(tas_validator, flyback_doc)


@pytest.mark.parametrize("field", ["onLevel", "offLevel", "reference"])
def test_pwm_missing_level_or_reference_rejected(tas_validator, flyback_doc, field):
    del _pwm(flyback_doc)[field]
    assert_invalid(tas_validator, flyback_doc)


def test_pwm_unknown_reference_kind_rejected(tas_validator, flyback_doc):
    _pwm(flyback_doc)["reference"] = {"kind": "supply", "node": "vin"}
    assert_invalid(tas_validator, flyback_doc)


def test_pwm_component_pin_reference_requires_pin(tas_validator, flyback_doc):
    _pwm(flyback_doc)["reference"] = {"kind": "componentPin", "component": "Q1"}
    assert_invalid(tas_validator, flyback_doc)


def test_pwm_node_reference_requires_node(tas_validator, flyback_doc):
    _pwm(flyback_doc)["reference"] = {"kind": "node"}
    assert_invalid(tas_validator, flyback_doc)


def test_pwm_ground_reference_is_closed(tas_validator, flyback_doc):
    _pwm(flyback_doc)["reference"] = {"kind": "ground", "node": "rect_out"}
    assert_invalid(tas_validator, flyback_doc)


def test_pwm_level_must_be_a_number(tas_validator, flyback_doc):
    _pwm(flyback_doc)["onLevel"] = "5V"
    assert_invalid(tas_validator, flyback_doc)


# --- node stimulus: a constant voltage on a net or component pin (ruling 167, TI's 0.33 V on PMP21112's PWM input) ---

def _node_stim(target=None, value=0.33, reference=None):
    return {"stage": "inverter", "signal": "voltage",
            "target": target or {"kind": "componentPin", "component": "C_in", "pin": "1"},
            "waveform": {"type": "constant", "value": value,
                         "reference": reference or {"kind": "ground"}}}


def _add_node_stim(doc, **kw):
    st = _node_stim(**kw)
    doc["simulation"]["stimulus"].append(st)
    return st


@pytest.mark.parametrize("target", [
    {"kind": "componentPin", "component": "C_in", "pin": "1"},
    {"kind": "componentPin", "component": "Q1", "pin": "TP"},   # a pin no connection wires
    {"kind": "net", "net": "dc_pos"},
])
def test_node_stimulus_targets_valid(tas_validator, flyback_doc, target):
    _add_node_stim(flyback_doc, target=target)
    assert_valid(tas_validator, flyback_doc)


@pytest.mark.parametrize("ref", [
    {"kind": "ground"},
    {"kind": "node", "node": "inverter.dc_neg"},
    {"kind": "componentPin", "component": "C_in", "pin": "2"},
])
def test_node_stimulus_reference_kinds_valid(tas_validator, flyback_doc, ref):
    _add_node_stim(flyback_doc, reference=ref, value=-1.5)
    assert_valid(tas_validator, flyback_doc)


def test_node_stimulus_requires_reference(tas_validator, flyback_doc):
    del _add_node_stim(flyback_doc)["waveform"]["reference"]
    assert_invalid(tas_validator, flyback_doc)


@pytest.mark.parametrize("field", ["stage", "signal", "target", "waveform"])
def test_node_stimulus_missing_field_rejected(tas_validator, flyback_doc, field):
    del _add_node_stim(flyback_doc)[field]
    assert_invalid(tas_validator, flyback_doc)


def test_node_stimulus_only_constant_waveform(tas_validator, flyback_doc):
    st = _add_node_stim(flyback_doc)
    st["waveform"] = copy.deepcopy(_pwm(flyback_doc))
    assert_invalid(tas_validator, flyback_doc)


def test_node_stimulus_cannot_name_a_component(tas_validator, flyback_doc):
    _add_node_stim(flyback_doc)["component"] = "Q1"
    assert_invalid(tas_validator, flyback_doc)


def test_switch_stimulus_cannot_have_a_target(tas_validator, flyback_doc):
    flyback_doc["simulation"]["stimulus"][0]["target"] = {"kind": "net", "net": "gate"}
    assert_invalid(tas_validator, flyback_doc)


def test_switch_stimulus_signal_voltage_rejected(tas_validator, flyback_doc):
    flyback_doc["simulation"]["stimulus"][0]["signal"] = "voltage"
    assert_invalid(tas_validator, flyback_doc)


@pytest.mark.parametrize("target", [
    {"kind": "ground"},
    {"kind": "port", "port": "dc+"},
    {"kind": "componentPin", "component": "C_in"},
    {"kind": "net"},
    {"kind": "net", "net": "dc_pos", "component": "C_in"},
])
def test_node_stimulus_bad_target_rejected(tas_validator, flyback_doc, target):
    _add_node_stim(flyback_doc, target=target)
    assert_invalid(tas_validator, flyback_doc)


def test_node_stimulus_value_must_be_a_number(tas_validator, flyback_doc):
    _add_node_stim(flyback_doc)["waveform"]["value"] = "0.33V"
    assert_invalid(tas_validator, flyback_doc)


def test_switch_constant_without_reference_still_valid(tas_validator, flyback_doc):
    flyback_doc["simulation"]["stimulus"][0]["waveform"] = {"type": "constant", "value": 1}
    assert_valid(tas_validator, flyback_doc)


# --- pwmSchedule stimulus: duty schedule over the line cycle (proposal S9) ---

PWM_SCHEDULE_FIELDS = ["type", "lineFrequency", "lineReference", "pulsesPerLinePeriod", "phase",
                       "pulseAlignment", "interpolation", "schedule", "deadTime", "onLevel",
                       "offLevel", "reference"]


def _schedule(flyback_doc):
    """Replace the example's pwm stimulus with a single-phase pwmSchedule; return it."""
    w = {
        "type": "pwmSchedule",
        "lineFrequency": 50.0,
        "lineReference": {"kind": "lineToLine", "port": "ac_l", "returnPort": "ac_n"},
        "pulsesPerLinePeriod": 2000,
        "phase": 0.0,
        "pulseAlignment": "periodStart",
        "interpolation": "linear",
        "schedule": [
            {"linePhase": 0.0, "dutyCycle": 1.0},
            {"linePhase": 90.0, "dutyCycle": 0.2},
            {"linePhase": 180.0, "dutyCycle": 1.0},
            {"linePhase": 270.0, "dutyCycle": 0.2},
        ],
        "deadTime": 0.0,
        "onLevel": 12.0,
        "offLevel": 0.0,
        "reference": {"kind": "ground"},
    }
    flyback_doc["simulation"]["stimulus"][0]["waveform"] = w
    return w


def test_pwm_schedule_single_phase_valid(tas_validator, flyback_doc):
    _schedule(flyback_doc)
    assert_valid(tas_validator, flyback_doc)


def _phase_to_neutral(w):
    w["lineReference"] = {"kind": "phaseToNeutral", "port": "ac_a"}


def _period_center(w):
    w["pulseAlignment"] = "periodCenter"


def _interleaved(w):
    w["phase"] = 180.0


def _bipolar(w):
    w["onLevel"], w["offLevel"] = 15.0, -4.0


def _component_pin_referenced(w):
    w["reference"] = {"kind": "componentPin", "component": "Q1", "pin": "source"}


@pytest.mark.parametrize("change", [
    _phase_to_neutral, _period_center, _interleaved, _bipolar, _component_pin_referenced,
])
def test_pwm_schedule_variants_valid(tas_validator, flyback_doc, change):
    change(_schedule(flyback_doc))
    assert_valid(tas_validator, flyback_doc)


@pytest.mark.parametrize("field", PWM_SCHEDULE_FIELDS)
def test_pwm_schedule_missing_field_rejected(tas_validator, flyback_doc, field):
    del _schedule(flyback_doc)[field]
    assert_invalid(tas_validator, flyback_doc)


def _extra_frequency(w):
    w["frequency"] = 100e3


def _duty_above_one(w):
    w["schedule"][1]["dutyCycle"] = 1.2


def _line_phase_360(w):
    w["schedule"][3]["linePhase"] = 360.0


def _one_breakpoint(w):
    w["schedule"] = w["schedule"][:1]


def _breakpoint_extra_key(w):
    w["schedule"][0]["voltage"] = 0.0


def _fractional_pulses(w):
    w["pulsesPerLinePeriod"] = 2000.5


def _zero_pulses(w):
    w["pulsesPerLinePeriod"] = 0


def _spline(w):
    w["interpolation"] = "spline"


def _unknown_alignment(w):
    w["pulseAlignment"] = "trailing"


def _phase_360(w):
    w["phase"] = 360.0


def _zero_line_frequency(w):
    w["lineFrequency"] = 0.0


def _line_to_line_without_return(w):
    del w["lineReference"]["returnPort"]


def _phase_to_neutral_with_return(w):
    w["lineReference"] = {"kind": "phaseToNeutral", "port": "ac_a", "returnPort": "ac_b"}


def _unknown_reference_kind(w):
    w["lineReference"]["kind"] = "lineToGround"


def _negative_dead_time(w):
    w["deadTime"] = -1e-9


def _pwm_fields_under_schedule(w):
    w["frequency"], w["dutyCycle"] = 100e3, 0.5


@pytest.mark.parametrize("change", [
    _extra_frequency, _duty_above_one, _line_phase_360, _one_breakpoint, _breakpoint_extra_key,
    _fractional_pulses, _zero_pulses, _spline, _unknown_alignment, _phase_360,
    _zero_line_frequency, _line_to_line_without_return, _phase_to_neutral_with_return,
    _unknown_reference_kind, _negative_dead_time, _pwm_fields_under_schedule,
])
def test_pwm_schedule_invalid_rejected(tas_validator, flyback_doc, change):
    change(_schedule(flyback_doc))
    assert_invalid(tas_validator, flyback_doc)


def test_pwm_stimulus_still_valid_beside_schedule(tas_validator, flyback_doc):
    assert _pwm(flyback_doc)["type"] == "pwm"
    assert_valid(tas_validator, flyback_doc)


def test_pwm_with_schedule_field_rejected(tas_validator, flyback_doc):
    _pwm(flyback_doc)["schedule"] = [{"linePhase": 0.0, "dutyCycle": 0.5},
                                     {"linePhase": 180.0, "dutyCycle": 0.5}]
    assert_invalid(tas_validator, flyback_doc)


# validate_topology.py: the cross-field checks the schema cannot express

def _validate_topology():
    import importlib.util
    spec = importlib.util.spec_from_file_location(
        "validate_topology", REPO / "scripts" / "validate_topology.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_topology_pwm_component_pin_reference_ok(flyback_doc):
    _pwm(flyback_doc)["reference"] = {"kind": "componentPin", "component": "Q1", "pin": "S"}
    errs, _ = _validate_topology().validate_tas(flyback_doc)
    assert errs == []


def test_topology_pwm_equal_levels_refused(flyback_doc):
    w = _pwm(flyback_doc)
    w["onLevel"] = w["offLevel"] = 5
    errs, _ = _validate_topology().validate_tas(flyback_doc)
    assert any("onLevel == offLevel" in e for e in errs), errs


def test_topology_pwm_reference_unknown_component_refused(flyback_doc):
    _pwm(flyback_doc)["reference"] = {"kind": "componentPin", "component": "Q9", "pin": "S"}
    errs, _ = _validate_topology().validate_tas(flyback_doc)
    assert any("reference" in e and "Q9" in e for e in errs), errs


def test_topology_pwm_reference_unknown_pin_refused(flyback_doc):
    _pwm(flyback_doc)["reference"] = {"kind": "componentPin", "component": "Q1", "pin": "source"}
    errs, _ = _validate_topology().validate_tas(flyback_doc)
    assert any("no connected pin 'source'" in e for e in errs), errs


# --- validate_topology.py: node stimulus (ruling 167) ---

def test_topology_node_stimulus_ok(flyback_doc):
    _add_node_stim(flyback_doc)
    _add_node_stim(flyback_doc, target={"kind": "net", "net": "dc_pos"})
    codes, errs = _codes(flyback_doc)
    assert errs == [], errs


def test_topology_node_stimulus_unwired_pin_ok(flyback_doc):
    _add_node_stim(flyback_doc, target={"kind": "componentPin", "component": "Q1", "pin": "TP"})
    codes, errs = _codes(flyback_doc)
    assert errs == [], errs


@pytest.mark.parametrize("kw,code", [
    ({"target": {"kind": "net", "net": "nowhere"}}, "nodeStimulusUnknownNet"),
    ({"target": {"kind": "componentPin", "component": "R99", "pin": "1"}}, "nodeStimulusUnknownComponent"),
    ({"reference": {"kind": "componentPin", "component": "Q9", "pin": "S"}}, "referenceUnknownComponent"),
    ({"reference": {"kind": "componentPin", "component": "C_in", "pin": "7"}}, "referenceUnknownPin"),
])
def test_topology_node_stimulus_unresolved_refused(flyback_doc, kw, code):
    _add_node_stim(flyback_doc, **kw)
    codes, errs = _codes(flyback_doc)
    assert code in codes, errs


def test_topology_node_stimulus_unknown_stage_refused(flyback_doc):
    _add_node_stim(flyback_doc)["stage"] = "nowhere"
    codes, errs = _codes(flyback_doc)
    assert "nodeStimulusUnknownStage" in codes, errs


def test_topology_node_stimulus_same_target_twice_refused(flyback_doc):
    _add_node_stim(flyback_doc)
    _add_node_stim(flyback_doc, value=1.0)
    codes, errs = _codes(flyback_doc)
    assert "nodeStimulusTargetTwice" in codes, errs


# --- validate_topology.py: waveform dispatch and the pwmSchedule checks (S9) ---

def _ac_schedule_doc(flyback_doc, input_type="acSinglePhase"):
    """The flyback example turned into an AC-input document driven by one pwmSchedule
    referenced to its two input terminals (Vin, GND_in). Returns (doc, waveform)."""
    reqs = flyback_doc["inputs"]["designRequirements"]
    reqs["inputType"] = input_type
    reqs["lineFrequency"] = {"minimum": 47.0, "nominal": 50.0, "maximum": 63.0}
    w = _schedule(flyback_doc)
    w["lineReference"] = {"kind": "lineToLine", "port": "Vin", "returnPort": "GND_in"}
    return flyback_doc, w


def _codes(doc):
    errs, _ = _validate_topology().validate_tas(doc)
    return [getattr(e, "code", None) for e in errs], errs


def test_topology_pwm_schedule_single_phase_ok(tas_validator, flyback_doc):
    doc, _ = _ac_schedule_doc(flyback_doc)
    assert_valid(tas_validator, doc)
    errs, _ = _validate_topology().validate_tas(doc)
    assert errs == []


def test_topology_constant_waveform_ok(flyback_doc):
    flyback_doc["simulation"]["stimulus"][0]["waveform"] = {"type": "constant", "value": 1}
    errs, _ = _validate_topology().validate_tas(flyback_doc)
    assert errs == []


@pytest.mark.parametrize("waveform", [{"type": "sine", "frequency": 50.0}, {}])
def test_topology_unknown_waveform_type_refused(flyback_doc, waveform):
    flyback_doc["simulation"]["stimulus"][0]["waveform"] = waveform
    codes, errs = _codes(flyback_doc)
    assert _validate_topology().Check.UNKNOWN_WAVEFORM_TYPE in codes, errs


def test_topology_pwm_schedule_equal_levels_refused(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["onLevel"] = w["offLevel"] = 5.0
    codes, errs = _codes(doc)
    assert _validate_topology().Check.LEVELS_EQUAL in codes, errs


@pytest.mark.parametrize("phases", [[0.0, 90.0, 90.0, 270.0], [0.0, 180.0, 90.0, 270.0]])
def test_topology_pwm_schedule_not_ascending_refused(flyback_doc, phases):
    doc, w = _ac_schedule_doc(flyback_doc)
    for bp, ph in zip(w["schedule"], phases):
        bp["linePhase"] = ph
    codes, errs = _codes(doc)
    assert _validate_topology().Check.SCHEDULE_NOT_ASCENDING in codes, errs


def test_topology_pwm_schedule_line_frequency_mismatch_refused(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    other = json.loads(json.dumps(doc["simulation"]["stimulus"][0]))
    other["waveform"]["lineFrequency"] = 60.0
    doc["simulation"]["stimulus"].append(other)
    codes, errs = _codes(doc)
    assert _validate_topology().Check.LINE_FREQUENCY_MISMATCH in codes, errs


def test_topology_pwm_schedule_line_frequency_outside_spec_refused(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["lineFrequency"] = 400.0
    codes, errs = _codes(doc)
    assert _validate_topology().Check.LINE_FREQUENCY_OUTSIDE_SPEC in codes, errs


def test_topology_pwm_schedule_line_frequency_spec_missing_refused(flyback_doc):
    doc, _ = _ac_schedule_doc(flyback_doc)
    del doc["inputs"]["designRequirements"]["lineFrequency"]
    codes, errs = _codes(doc)
    assert _validate_topology().Check.LINE_FREQUENCY_SPEC_MISSING in codes, errs


def test_topology_pwm_schedule_dc_input_refused(flyback_doc):
    doc, _ = _ac_schedule_doc(flyback_doc, input_type="dc")
    codes, errs = _codes(doc)
    assert _validate_topology().Check.INPUT_TYPE_NOT_AC in codes, errs


@pytest.mark.parametrize("field,port", [("port", "Vout"), ("port", "sw_node"),
                                        ("returnPort", "no_such_net")])
def test_topology_pwm_schedule_line_reference_port_not_ac_input_refused(flyback_doc, field, port):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["lineReference"][field] = port
    codes, errs = _codes(doc)
    assert _validate_topology().Check.LINE_REFERENCE_PORT_NOT_AC_INPUT in codes, errs


def test_topology_pwm_schedule_line_reference_same_port_refused(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["lineReference"]["returnPort"] = "Vin"
    codes, errs = _codes(doc)
    assert _validate_topology().Check.LINE_REFERENCE_SAME_PORT in codes, errs


def test_topology_pwm_schedule_phase_to_neutral_three_phase_ok(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc, input_type="acThreePhase")
    w["lineReference"] = {"kind": "phaseToNeutral", "port": "Vin"}
    errs, _ = _validate_topology().validate_tas(doc)
    assert errs == []


def test_topology_pwm_schedule_phase_to_neutral_single_phase_refused(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["lineReference"] = {"kind": "phaseToNeutral", "port": "Vin"}
    codes, errs = _codes(doc)
    assert _validate_topology().Check.PHASE_TO_NEUTRAL_NOT_THREE_PHASE in codes, errs


def test_topology_pwm_schedule_line_reference_unknown_kind_refused(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["lineReference"] = {"kind": "lineToStar", "port": "Vin"}
    codes, errs = _codes(doc)
    assert _validate_topology().Check.LINE_REFERENCE_UNKNOWN_KIND in codes, errs


def test_topology_pwm_schedule_component_pin_reference_ok(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["reference"] = {"kind": "componentPin", "component": "Q1", "pin": "S"}
    errs, _ = _validate_topology().validate_tas(doc)
    assert errs == []


def test_topology_pwm_schedule_reference_unknown_component_refused(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["reference"] = {"kind": "componentPin", "component": "Q9", "pin": "S"}
    codes, errs = _codes(doc)
    assert _validate_topology().Check.REFERENCE_UNKNOWN_COMPONENT in codes, errs


def test_topology_pwm_schedule_reference_unknown_pin_refused(flyback_doc):
    doc, w = _ac_schedule_doc(flyback_doc)
    w["reference"] = {"kind": "componentPin", "component": "Q1", "pin": "source"}
    codes, errs = _codes(doc)
    assert _validate_topology().Check.REFERENCE_UNKNOWN_PIN in codes, errs


def test_simulation_rejects_raw_spice_commands(tas_validator, flyback_doc):
    # The old SPICE-specific 'commands' key is gone; the block is closed.
    flyback_doc["simulation"] = {"commands": [{"text": ".tran 1u 10m"}]}
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# outputs.json — typed result tree
# ---------------------------------------------------------------------------

def test_outputs_validates(tas_validator, flyback_doc):
    flyback_doc["outputs"] = {
        "metrics": {"volume": 3.5e-5, "mass": 0.12},
        "operatingPoints": [
            {
                "name": "full_load_Vin_nom",
                "efficiency": 0.89,
                "switchingFrequency": 100000,
                "inputCurrent": {"rms": 0.55, "peak": 1.2, "ripplePkPk": 0.4},
                "outputResults": [
                    {"name": "12V", "voltageMean": 12.01, "voltageRipplePkPk": 0.08, "currentMean": 2.0}
                ],
                "stageResults": [
                    {
                        "stage": "inverter",
                        "loss": 1.4,
                        "dutyCycle": 0.42,
                        "componentResults": [
                            {"component": "Q1", "loss": 1.1, "temperature": 78.0},
                            {"component": "C_in", "loss": 0.3, "temperature": 45.0},
                        ],
                    }
                ],
            }
        ],
    }
    assert_valid(tas_validator, flyback_doc)


def test_outputs_negative_loss_rejected(tas_validator, flyback_doc):
    flyback_doc["outputs"] = {
        "operatingPoints": [{
            "name": "x",
            "stageResults": [{"stage": "inverter", "loss": -0.1}],
        }]
    }
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# inputs.json — designRequirements: outputs[], inputType, isolation, AC fields
# ---------------------------------------------------------------------------

def test_design_outputs_required(tas_validator, flyback_doc):
    del flyback_doc["inputs"]["designRequirements"]["outputs"]
    assert_invalid(tas_validator, flyback_doc)


def test_design_outputs_min_one(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["outputs"] = []
    assert_invalid(tas_validator, flyback_doc)


def test_design_output_regulation_enum(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["outputs"][0]["regulation"] = "magic"
    assert_invalid(tas_validator, flyback_doc)


def test_design_output_negative_voltage_allowed(tas_validator, flyback_doc):
    # Polarity is encoded by sign of the voltage.
    flyback_doc["inputs"]["designRequirements"]["outputs"][0]["voltage"] = {"nominal": -12.0}
    assert_valid(tas_validator, flyback_doc)


def test_input_type_required(tas_validator, flyback_doc):
    del flyback_doc["inputs"]["designRequirements"]["inputType"]
    assert_invalid(tas_validator, flyback_doc)


def test_dc_input_forbids_line_frequency(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["lineFrequency"] = {"nominal": 50}
    assert_invalid(tas_validator, flyback_doc)


def test_dc_input_forbids_power_factor(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["powerFactorMinimum"] = 0.95
    assert_invalid(tas_validator, flyback_doc)


def test_dc_input_forbids_hold_up_time(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["holdUpTimeMinimum"] = 0.02
    assert_invalid(tas_validator, flyback_doc)


def test_ac_input_requires_line_frequency(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["inputType"] = "acSinglePhase"
    flyback_doc["inputs"]["designRequirements"]["inputVoltage"] = {"nominal": 230}
    # missing lineFrequency
    assert_invalid(tas_validator, flyback_doc)


def test_ac_input_with_pfc_and_holdup_valid(tas_validator, flyback_doc):
    dr = flyback_doc["inputs"]["designRequirements"]
    dr["inputType"] = "acSinglePhase"
    dr["inputVoltage"] = {"minimum": 90, "nominal": 230, "maximum": 264}
    dr["lineFrequency"] = {"minimum": 47, "nominal": 50, "maximum": 63}
    dr["powerFactorMinimum"] = 0.95
    dr["holdUpTimeMinimum"] = 0.020
    dr["bidirectional"] = False
    assert_valid(tas_validator, flyback_doc)


def test_isolation_voltage_optional_and_positive(tas_validator, flyback_doc):
    dr = flyback_doc["inputs"]["designRequirements"]
    del dr["isolationVoltage"]
    assert_valid(tas_validator, flyback_doc)
    dr["isolationVoltage"] = 0
    assert_invalid(tas_validator, flyback_doc)
    dr["isolationVoltage"] = 1500
    assert_valid(tas_validator, flyback_doc)


def test_power_factor_max_one(tas_validator, flyback_doc):
    dr = flyback_doc["inputs"]["designRequirements"]
    dr["inputType"] = "acSinglePhase"
    dr["inputVoltage"] = {"nominal": 230}
    dr["lineFrequency"] = {"nominal": 50}
    dr["powerFactorMinimum"] = 1.5
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# inputs.json — operatingPoint.outputs[]
# ---------------------------------------------------------------------------

def test_oppoint_outputs_required(tas_validator, flyback_doc):
    del flyback_doc["inputs"]["operatingPoints"][0]["outputs"]
    assert_invalid(tas_validator, flyback_doc)


def test_oppoint_output_voltage_setpoint_optional(tas_validator, flyback_doc):
    flyback_doc["inputs"]["operatingPoints"][0]["outputs"][0]["voltage"] = 12.5
    assert_valid(tas_validator, flyback_doc)


def test_oppoint_output_current_alternative(tas_validator, flyback_doc):
    out = flyback_doc["inputs"]["operatingPoints"][0]["outputs"][0]
    del out["power"]
    out["current"] = 2.0
    assert_valid(tas_validator, flyback_doc)


def test_oppoint_output_zero_current_is_no_load(tas_validator, flyback_doc):
    out = flyback_doc["inputs"]["operatingPoints"][0]["outputs"][0]
    del out["power"]
    out["current"] = 0
    assert_valid(tas_validator, flyback_doc)
    out["current"] = -0.1
    assert_invalid(tas_validator, flyback_doc)


def test_oppoint_output_zero_power_is_still_rejected(tas_validator, flyback_doc):
    # No load has one spelling, current 0: a 0 W load stays invalid.
    out = flyback_doc["inputs"]["operatingPoints"][0]["outputs"][0]
    out.pop("current", None)
    out["power"] = 0
    assert_invalid(tas_validator, flyback_doc)


def test_oppoint_dutyCycle_no_longer_in_oppoint(tas_validator, flyback_doc):
    # dutyCycle was moved out of operatingPoint into outputs.stageResults.
    flyback_doc["inputs"]["operatingPoints"][0]["dutyCycle"] = 0.5
    assert_invalid(tas_validator, flyback_doc)


# ---------------------------------------------------------------------------
# outputs.json — new result fields
# ---------------------------------------------------------------------------

def test_output_result_negative_ripple_rejected(tas_validator, flyback_doc):
    flyback_doc["outputs"] = {
        "operatingPoints": [{
            "name": "x",
            "outputResults": [
                {"name": "12V", "voltageMean": 12.0, "voltageRipplePkPk": -0.05, "currentMean": 2.0}
            ],
        }]
    }
    assert_invalid(tas_validator, flyback_doc)


def test_input_current_rejects_negative(tas_validator, flyback_doc):
    flyback_doc["outputs"] = {
        "operatingPoints": [{
            "name": "x",
            "inputCurrent": {"rms": -0.1},
        }]
    }
    assert_invalid(tas_validator, flyback_doc)


def test_achieved_power_factor_max_one(tas_validator, flyback_doc):
    flyback_doc["outputs"] = {
        "operatingPoints": [{"name": "x", "achievedPowerFactor": 1.5}]
    }
    assert_invalid(tas_validator, flyback_doc)


def test_stage_result_dutyCycle_range(tas_validator, flyback_doc):
    for d in (0, 1, -0.1, 1.1):
        flyback_doc["outputs"] = {
            "operatingPoints": [{
                "name": "x",
                "stageResults": [{"stage": "inverter", "loss": 0.5, "dutyCycle": d}],
            }]
        }
        assert_invalid(tas_validator, flyback_doc)


def _with_stage_result(flyback_doc, stage_result):
    doc = copy.deepcopy(flyback_doc)
    doc["outputs"] = {"operatingPoints": [{"name": "x", "stageResults": [stage_result]}]}
    return doc


# --- S4: loss breakdown, typed notComputable, control variables ---

def test_loss_breakdown_computed_notcomputable_notapplicable_valid(tas_validator, flyback_doc):
    assert_valid(tas_validator, _with_stage_result(flyback_doc, {
        "stage": "rectifier",
        "lossNotComputable": {"reason": "componentLossNotComputable", "components": ["D1"]},
        "componentResults": [
            {"component": "D1", "lossBreakdown": [
                {"status": "computed", "mechanism": "diodeConduction", "loss": 0.4},
                {"status": "notComputable", "mechanism": "reverseRecovery", "reason": "missingTestConditions",
                 "fields": ["manufacturerInfo.datasheetInfo.electrical.reverseRecoveryCharge"]},
            ]},
            {"component": "D2", "loss": 0.3, "lossBreakdown": [
                {"status": "computed", "mechanism": "diodeConduction", "loss": 0.3},
                {"status": "notApplicable", "mechanism": "reverseRecovery"},
            ]},
        ],
    }))


def test_stage_result_loss_and_loss_not_computable_rejected(tas_validator, flyback_doc):
    assert_invalid(tas_validator, _with_stage_result(flyback_doc, {
        "stage": "rectifier", "loss": 0.5,
        "lossNotComputable": {"reason": "componentLossNotComputable", "components": ["D1"]},
    }))


def test_stage_result_neither_loss_nor_loss_not_computable_rejected(tas_validator, flyback_doc):
    assert_invalid(tas_validator, _with_stage_result(flyback_doc, {"stage": "rectifier", "dutyCycle": 0.4}))


def test_component_loss_beside_not_computable_entry_rejected(tas_validator, flyback_doc):
    assert_invalid(tas_validator, _with_stage_result(flyback_doc, {
        "stage": "rectifier",
        "lossNotComputable": {"reason": "componentLossNotComputable", "components": ["D1"]},
        "componentResults": [{"component": "D1", "loss": 0.4, "lossBreakdown": [
            {"status": "computed", "mechanism": "diodeConduction", "loss": 0.4},
            {"status": "notComputable", "mechanism": "reverseRecovery", "reason": "missingData"},
        ]}],
    }))


def test_loss_breakdown_unknown_mechanism_or_reason_rejected(tas_validator, flyback_doc):
    for entry in (
        {"status": "computed", "mechanism": "telepathy", "loss": 0.1},
        {"status": "notComputable", "mechanism": "reverseRecovery", "reason": "noIdea"},
        {"status": "notApplicable", "mechanism": "reverseRecovery", "loss": 0.0},
    ):
        assert_invalid(tas_validator, _with_stage_result(flyback_doc, {
            "stage": "rectifier", "loss": 0.1,
            "componentResults": [{"component": "D1", "lossBreakdown": [entry]}],
        }))


def test_control_variables_valid(tas_validator, flyback_doc):
    q1 = {"stage": "inverter", "component": "Q1"}
    q2 = {"stage": "inverter", "component": "Q2"}
    assert_valid(tas_validator, _with_stage_result(flyback_doc, {
        "stage": "inverter", "loss": 1.0,
        "controlVariables": [
            {"kind": "dutyCycle", "value": 0.45, "switches": [q1]},
            {"kind": "phaseShift", "value": 30.0, "switches": [q2], "relativeTo": [q1]},
            {"kind": "switchingFrequency", "value": 100e3, "switches": [q1, q2]},
        ],
    }))


@pytest.mark.parametrize("cv", [
    {"kind": "dutyCycle", "value": 1.0, "switches": [{"stage": "inverter", "component": "Q1"}]},
    {"kind": "phaseShift", "value": 30.0, "switches": [{"stage": "inverter", "component": "Q1"}]},
    {"kind": "switchingFrequency", "value": 0, "switches": [{"stage": "inverter", "component": "Q1"}]},
    {"kind": "dutyCycle", "value": 0.5, "switches": []},
    {"kind": "dutyCycle", "value": 0.5, "switches": [{"component": "Q1"}]},
    {"kind": "dutyCycle", "value": 0.5, "switches": [{"stage": "inverter", "component": "Q1"}], "phase": 0},
    {"kind": "deadTime", "value": 1e-7, "switches": [{"stage": "inverter", "component": "Q1"}]},
])
def test_control_variable_invalid_variants_rejected(tas_validator, flyback_doc, cv):
    assert_invalid(tas_validator, _with_stage_result(flyback_doc, {
        "stage": "inverter", "loss": 1.0, "controlVariables": [cv],
    }))


def test_control_variables_empty_rejected(tas_validator, flyback_doc):
    assert_invalid(tas_validator, _with_stage_result(flyback_doc, {
        "stage": "inverter", "loss": 1.0, "controlVariables": [],
    }))


def test_metrics_no_longer_accepts_cost(tas_validator, flyback_doc):
    flyback_doc["outputs"] = {"metrics": {"cost": 5.0}}
    assert_invalid(tas_validator, flyback_doc)


# ── simulation.initialConditions: node voltages and (since 2026-09-24) winding currents ──

def _with_ics(flyback_doc, ics):
    doc = copy.deepcopy(flyback_doc)
    doc.setdefault("simulation", {})["initialConditions"] = ics
    return doc


def test_initial_node_voltage_validates(tas_validator, flyback_doc):
    assert_valid(tas_validator, _with_ics(flyback_doc, [
        {"node": "Vout", "voltage": 12.0},
        {"node": "flybuckCell.vout_sec", "voltage": 10.0},
    ]))


def test_initial_branch_current_validates(tas_validator, flyback_doc):
    assert_valid(tas_validator, _with_ics(flyback_doc, [
        {"node": "Vout", "voltage": 12.0},
        {"stage": "flybuckCell", "component": "T1", "current": 0.02},
        {"stage": "flybuckCell", "component": "T1", "winding": 1, "current": -0.1},
    ]))


def test_initial_branch_current_requires_stage_component_current(tas_validator, flyback_doc):
    assert_invalid(tas_validator, _with_ics(flyback_doc, [{"component": "T1", "current": 0.02}]))
    assert_invalid(tas_validator, _with_ics(flyback_doc, [{"stage": "cell", "component": "T1"}]))


def test_initial_condition_cannot_mix_voltage_and_current(tas_validator, flyback_doc):
    assert_invalid(tas_validator, _with_ics(flyback_doc, [
        {"node": "Vout", "voltage": 12.0, "stage": "cell", "component": "T1", "current": 1.0}]))
    assert_invalid(tas_validator, _with_ics(flyback_doc, [
        {"stage": "cell", "component": "T1", "winding": -1, "current": 1.0}]))


# ---------------------------------------------------------------------------
# validate_topology.py: topology.gateSignalGroups consistency (S3)
# ---------------------------------------------------------------------------

def _add_switch(doc, name):
    """Add a placeholder MOSFET `name` to the buck brick, in parallel with D1 (drain at
    sw_node, source at return), with its gate on a new brick port. Returns nothing."""
    brick = doc["topology"]["stages"][0]["circuit"]
    brick["components"].append({"name": name, "data": f"TAS/data/mosfets.ndjson?placeholder={name}"})
    brick["ports"].append({"name": f"gate_{name}"})
    for conn in brick["connections"]:
        if conn["name"] == "sw_node":
            conn["endpoints"].append({"component": name, "pin": "D"})
        elif conn["name"] == "return":
            conn["endpoints"].append({"component": name, "pin": "S"})
    brick["connections"].append({"name": f"gate_{name}", "endpoints": [
        {"component": name, "pin": "G"}, {"port": f"gate_{name}"}]})


def _pwm_stimulus(component, duty, phase=None):
    w = {"type": "pwm", "frequency": 500000, "dutyCycle": duty, "onLevel": 5, "offLevel": 0,
         "reference": {"kind": "ground"}}
    if phase is not None:
        w["phase"] = phase
    return {"stage": "power_stage", "component": component, "signal": "gate", "waveform": w}


@pytest.fixture
def sync_buck_doc():
    """The buck example made synchronous in memory: low-side Q2 beside D1, two groups S1 = {Q1}
    and S1bar = {Q2} complementary. Q1 duty 0.42 at phase 0, stated explicitly (the example
    omits it, and a complement with an unstated phase is refused); Q2 duty 1 - 0.42 - 2*0.01 at phase 360*(0.42 + 0.01), the Kirchhoff buck rule
    (dead band 0.01 of the period on each edge)."""
    doc = json.loads((EXAMPLES_DIR / "02_buck_12v_to_5v.json").read_text())
    _add_switch(doc, "Q2")
    _stim(doc, "Q1")["waveform"]["phase"] = 0.0
    doc["simulation"]["stimulus"].append(_pwm_stimulus("Q2", 1 - 0.42 - 2 * 0.01, (0.42 + 0.01) * 360))
    doc["topology"]["gateSignalGroups"] = [
        {"name": "S1", "members": [{"stage": "power_stage", "component": "Q1"}],
         "complementOf": "S1bar"},
        {"name": "S1bar", "members": [{"stage": "power_stage", "component": "Q2"}],
         "complementOf": "S1"},
    ]
    return doc


def _group(doc, name):
    return next(g for g in doc["topology"]["gateSignalGroups"] if g["name"] == name)


def _stim(doc, component):
    return next(st for st in doc["simulation"]["stimulus"] if st["component"] == component)


def _schedule_pair(doc, align_b="periodEnd", duty_b=None):
    """Turn the sync buck into an AC document whose S1/S1bar are pwmSchedule drives."""
    reqs = doc["inputs"]["designRequirements"]
    reqs["inputType"] = "acSinglePhase"
    reqs["lineFrequency"] = {"minimum": 47.0, "maximum": 63.0}
    duties = [0.9, 0.2, 0.9, 0.2]
    for comp, align, ds in (("Q1", "periodStart", duties),
                            ("Q2", align_b, duty_b or [1 - d for d in duties])):
        _stim(doc, comp)["waveform"] = {
            "type": "pwmSchedule", "lineFrequency": 50.0,
            "lineReference": {"kind": "lineToLine", "port": "Vin", "returnPort": "GND"},
            "pulsesPerLinePeriod": 2000, "phase": 0.0, "pulseAlignment": align,
            "interpolation": "linear",
            "schedule": [{"linePhase": p, "dutyCycle": d}
                         for p, d in zip([0.0, 90.0, 180.0, 270.0], ds)],
            "deadTime": 0.0, "onLevel": 5.0, "offLevel": 0.0, "reference": {"kind": "ground"}}


def test_gate_groups_sync_buck_ok(tas_validator, sync_buck_doc):
    assert_valid(tas_validator, sync_buck_doc)
    errs, _ = _validate_topology().validate_tas(sync_buck_doc)
    assert errs == []


def test_gate_groups_exact_complement_ok(sync_buck_doc):
    # phase_b = phase_a + 360*D_a and D_a + D_b = 1: no gap, no overlap
    _stim(sync_buck_doc, "Q2")["waveform"].update(dutyCycle=1 - 0.42, phase=0.42 * 360)
    errs, _ = _validate_topology().validate_tas(sync_buck_doc)
    assert errs == []


def test_gate_groups_pwm_schedule_complement_ok(tas_validator, sync_buck_doc):
    _schedule_pair(sync_buck_doc)
    assert_valid(tas_validator, sync_buck_doc)
    errs, _ = _validate_topology().validate_tas(sync_buck_doc)
    assert errs == []


def test_gate_groups_opaque_brick_member_is_a_note(flyback_doc):
    flyback_doc["topology"]["gateSignalGroups"] = [
        {"name": "F", "members": [{"stage": "filter", "component": "L1"}]}]
    flyback_doc["simulation"].pop("stimulus")
    errs, notes = _validate_topology().validate_tas(flyback_doc)
    assert errs == []
    assert any("gateSignalGroups[0]" in n for n in notes), notes


def test_gate_groups_undriven_member_ok_without_stimuli(sync_buck_doc):
    sync_buck_doc["simulation"].pop("stimulus")
    errs, _ = _validate_topology().validate_tas(sync_buck_doc)
    assert errs == []


def test_gate_groups_member_unknown_stage_refused(sync_buck_doc):
    _group(sync_buck_doc, "S1")["members"][0]["stage"] = "no_such_stage"
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.GROUP_MEMBER_UNRESOLVED in codes, errs


def test_gate_groups_member_not_a_switch_refused(sync_buck_doc):
    _group(sync_buck_doc, "S1")["members"].append({"stage": "power_stage", "component": "D1"})
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.GROUP_MEMBER_NOT_SWITCH in codes, errs


def test_gate_groups_duplicate_name_refused(sync_buck_doc):
    _group(sync_buck_doc, "S1bar")["name"] = "S1"
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.GROUP_NAME_DUPLICATE in codes, errs


def test_gate_groups_switch_in_two_groups_refused(sync_buck_doc):
    sync_buck_doc["topology"]["gateSignalGroups"].append(
        {"name": "S2", "members": [{"stage": "power_stage", "component": "Q1"}]})
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.GROUP_MEMBER_IN_TWO_GROUPS in codes, errs


def test_gate_groups_complement_unknown_group_refused(sync_buck_doc):
    _group(sync_buck_doc, "S1bar")["complementOf"] = "S9"
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.COMPLEMENT_UNKNOWN_GROUP in codes, errs


def test_gate_groups_complement_self_refused(sync_buck_doc):
    _group(sync_buck_doc, "S1bar")["complementOf"] = "S1bar"
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.COMPLEMENT_SELF in codes, errs


def _third_group(doc, complement_of=None):
    _add_switch(doc, "Q3")
    doc["simulation"]["stimulus"].append(_pwm_stimulus("Q3", 0.42))
    g = {"name": "S2", "members": [{"stage": "power_stage", "component": "Q3"}]}
    if complement_of:
        g["complementOf"] = complement_of
    doc["topology"]["gateSignalGroups"].append(g)


def test_gate_groups_complement_asymmetric_refused(sync_buck_doc):
    _third_group(sync_buck_doc)
    _group(sync_buck_doc, "S1bar")["complementOf"] = "S2"
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.COMPLEMENT_ASYMMETRIC in codes, errs


def test_gate_groups_complement_named_twice_refused(sync_buck_doc):
    _third_group(sync_buck_doc, complement_of="S1")
    del _group(sync_buck_doc, "S1")["complementOf"]
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.COMPLEMENT_NAMED_TWICE in codes, errs


def test_gate_groups_member_undriven_refused(sync_buck_doc):
    sync_buck_doc["simulation"]["stimulus"].remove(_stim(sync_buck_doc, "Q2"))
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.GROUP_MEMBER_UNDRIVEN in codes, errs


def test_gate_groups_node_stimulus_does_not_make_a_document_open_loop(sync_buck_doc):
    """With no switch stimulus the groups are structural only (no drive needed); adding a
    node stimulus (ruling 167) must not turn that into an open-loop document whose undriven
    members are refused."""
    sync_buck_doc["simulation"]["stimulus"] = []
    assert _codes(copy.deepcopy(sync_buck_doc))[0] == []
    sync_buck_doc["simulation"]["stimulus"].append(
        {"stage": "power_stage", "signal": "voltage",
         "target": {"kind": "componentPin", "component": "Q1", "pin": "TP"},
         "waveform": {"type": "constant", "value": 0.33, "reference": {"kind": "ground"}}})
    codes, errs = _codes(sync_buck_doc)
    assert codes == [], errs


def test_gate_groups_member_multiple_stimuli_refused(sync_buck_doc):
    sync_buck_doc["simulation"]["stimulus"].append(copy.deepcopy(_stim(sync_buck_doc, "Q2")))
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.GROUP_MEMBER_MULTIPLE_STIMULI in codes, errs


@pytest.mark.parametrize("field,value", [("dutyCycle", 0.40), ("phase", 10.0),
                                         ("frequency", 400000), ("deadTime", 50e-9)])
def test_gate_groups_member_drive_mismatch_refused(sync_buck_doc, field, value):
    _add_switch(sync_buck_doc, "Q3")
    st = _pwm_stimulus("Q3", 0.42)
    st["waveform"][field] = value
    sync_buck_doc["simulation"]["stimulus"].append(st)
    _group(sync_buck_doc, "S1")["members"].append({"stage": "power_stage", "component": "Q3"})
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.GROUP_DRIVE_MISMATCH in codes, errs


@pytest.mark.parametrize("waveform", [{"frequency": 400000},
                                      {"type": "constant", "value": 0}])
def test_gate_groups_complement_drive_mismatch_refused(sync_buck_doc, waveform):
    w = _stim(sync_buck_doc, "Q2")["waveform"]
    if waveform.get("type") == "constant":
        _stim(sync_buck_doc, "Q2")["waveform"] = waveform
    else:
        w.update(waveform)
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.COMPLEMENT_DRIVE_MISMATCH in codes, errs


@pytest.mark.parametrize("duty,phase", [(0.58, 0.0), (0.6, 0.42 * 360), (0.58, 0.40 * 360)])
def test_gate_groups_complement_overlap_refused(sync_buck_doc, duty, phase):
    _stim(sync_buck_doc, "Q2")["waveform"].update(dutyCycle=duty, phase=phase)
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.COMPLEMENT_OVERLAP in codes, errs


@pytest.mark.parametrize("align_b,duty_b", [("periodEnd", [0.1, 0.8, 0.1, 0.7]),
                                            ("periodStart", None)])
def test_gate_groups_schedule_complement_not_inverse_refused(sync_buck_doc, align_b, duty_b):
    _schedule_pair(sync_buck_doc, align_b=align_b, duty_b=duty_b)
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.COMPLEMENT_SCHEDULE_NOT_INVERSE in codes, errs


def test_gate_groups_schedule_complement_period_center_refused(sync_buck_doc):
    _schedule_pair(sync_buck_doc, align_b="periodCenter")
    codes, errs = _codes(sync_buck_doc)
    assert _validate_topology().Check.COMPLEMENT_PERIOD_CENTER in codes, errs


def test_gate_groups_complement_unstated_phase_refused(sync_buck_doc):
    # A pwm phase is optional and its absence has no stated meaning, so a complement pair
    # whose phase is absent cannot be overlap-checked and is refused (Alf, 2026-12-07).
    del _stim(sync_buck_doc, "Q1")["waveform"]["phase"]
    codes, _ = _codes(sync_buck_doc)
    assert "complementPhaseUnstated" in codes


def test_gate_groups_stated_vs_absent_dead_time_is_a_group_mismatch(sync_buck_doc):
    # Inside one group, deadTime stated on one member and absent on another is a mismatch,
    # never 'absent = 0'.
    _add_switch(sync_buck_doc, "Q3")
    st = _pwm_stimulus("Q3", 0.42, 0.0)
    st["waveform"]["deadTime"] = 0.0
    sync_buck_doc["simulation"]["stimulus"].append(st)
    _group(sync_buck_doc, "S1")["members"].append({"stage": "power_stage", "component": "Q3"})
    codes, _ = _codes(sync_buck_doc)
    assert "groupDriveMismatch" in codes


# --- negative-polarity DC input (draft) ------------------------------------

def _neg_doc():
    return json.loads((EXAMPLES_DIR / "03_negative_input_dc_48v_to_14v5.json").read_text())


def test_negative_dc_input_example_valid(tas_validator):
    assert_valid(tas_validator, _neg_doc())


def test_negative_dc_input_mixed_sign_rejected(tas_validator):
    d = _neg_doc()
    d["inputs"]["designRequirements"]["inputVoltage"] = {"minimum": -60, "nominal": -48, "maximum": 35}
    for op in d["inputs"]["operatingPoints"]:
        op["inputVoltage"] = abs(op["inputVoltage"])  # isolate the design-requirement rule
    assert_invalid(tas_validator, d)


def test_dc_input_zero_bound_rejected(tas_validator):
    d = _neg_doc()
    d["inputs"]["designRequirements"]["inputVoltage"] = {"minimum": -60, "maximum": 0}
    for op in d["inputs"]["operatingPoints"]:
        op["inputVoltage"] = abs(op["inputVoltage"])  # isolate the design-requirement rule
    assert_invalid(tas_validator, d)


def test_operating_point_zero_input_rejected(tas_validator):
    d = _neg_doc()
    d["inputs"]["operatingPoints"][0]["inputVoltage"] = 0
    assert_invalid(tas_validator, d)


def test_ac_negative_input_rejected(tas_validator, flyback_doc):
    dr = flyback_doc["inputs"]["designRequirements"]
    dr["inputType"] = "acSinglePhase"
    dr["inputVoltage"] = {"nominal": -230}
    dr["lineFrequency"] = {"nominal": 50}
    assert_invalid(tas_validator, flyback_doc)


def test_dc_input_zero_nominal_rejected(tas_validator):
    d = _neg_doc()
    d["inputs"]["designRequirements"]["inputVoltage"] = {"nominal": 0}
    for op in d["inputs"]["operatingPoints"]:
        op["inputVoltage"] = abs(op["inputVoltage"])  # isolate the design-requirement rule
    assert_invalid(tas_validator, d)


def test_dc_input_positive_range_with_zero_minimum_rejected(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["inputVoltage"] = {
        "minimum": 0, "nominal": 48, "maximum": 60}
    assert_invalid(tas_validator, flyback_doc)


def test_dc_input_mixed_sign_positive_nominal_rejected(tas_validator, flyback_doc):
    flyback_doc["inputs"]["designRequirements"]["inputVoltage"] = {
        "minimum": -5, "nominal": 48, "maximum": 60}
    assert_invalid(tas_validator, flyback_doc)


# --- validate_topology: operating-point input sign vs the requirement's ----

def test_topology_negative_input_example_clean():
    codes, errs = _codes(_neg_doc())
    assert errs == [], errs


def test_topology_positive_examples_have_no_input_sign_finding(flyback_doc):
    vt = _validate_topology()
    codes, errs = _codes(flyback_doc)
    assert vt.Check.INPUT_VOLTAGE_SIGN_MISMATCH not in codes, errs
    assert vt.Check.INPUT_VOLTAGE_SPEC_SIGN_UNDEFINED not in codes, errs


def test_topology_positive_op_under_negative_requirement_refused(tas_validator):
    d = _neg_doc()
    d["inputs"]["operatingPoints"][1]["inputVoltage"] = 35.0
    assert_valid(tas_validator, d)   # schema alone cannot see it
    codes, errs = _codes(d)
    assert codes.count(_validate_topology().Check.INPUT_VOLTAGE_SIGN_MISMATCH) == 1, errs


def test_topology_negative_op_under_positive_requirement_refused(tas_validator, flyback_doc):
    flyback_doc["inputs"]["operatingPoints"][0]["inputVoltage"] *= -1
    assert_valid(tas_validator, flyback_doc)   # schema alone cannot see it
    codes, errs = _codes(flyback_doc)
    assert _validate_topology().Check.INPUT_VOLTAGE_SIGN_MISMATCH in codes, errs


def test_topology_mixed_sign_requirement_reported_not_skipped():
    d = _neg_doc()
    d["inputs"]["designRequirements"]["inputVoltage"] = {"minimum": -60, "maximum": 35}
    codes, errs = _codes(d)
    assert _validate_topology().Check.INPUT_VOLTAGE_SPEC_SIGN_UNDEFINED in codes, errs


# ---------------------------------------------------------------------------
# PEAS frequencyCurve, reached through the two families that carry it
# (RFAS rfFilter.electrical.frequencyCurves, CONAS familyDataInterface.frequencyCurves)
# ---------------------------------------------------------------------------

@pytest.fixture(scope="session")
def peas_validator(schemas, registry):
    return Draft202012Validator(schemas["https://psma.com/peas/peas.json"], registry=registry)


def _fc_il(**kw):
    c = {"quantity": "insertionLoss", "unit": "dB", "basis": "typical",
         "excitationPort": "IN", "responsePort": "OUT",
         "conditions": {"referenceImpedance": 50.0, "temperature": 20.0},
         "xData": [1.0e8, 9.15e8, 1.83e9], "yData": [0.1, 0.4, 35.0]}
    c.update(kw)
    return {k: v for k, v in c.items() if v is not None}


def _fc_rf_filter(curves):
    return {"inputs": {"designRequirements": {"name": "915 MHz low-pass", "family": "rfFilter"}},
            "rf": {"rfFilter": {"manufacturerInfo": {"name": "Würth Elektronik", "datasheetInfo": {
                "part": {"partNumber": "748111009"},
                "electrical": {"response": "lowPass", "frequencyCurves": curves}}}}}}


def _fc_lan_jack(curves, **family):
    fd = {"family": "dataInterface", "interfaceStandard": "RJ45", "integratedMagnetics": True,
          "frequencyCurves": curves}
    fd.update(family)
    return {"inputs": {"designRequirements": {}},
            "connector": {"manufacturerInfo": {"name": "Würth Elektronik", "datasheetInfo": {
                "part": {"partNumber": "7497011611A"},
                "electrical": {"dielectricWithstandingVoltage": 1500.0},
                "mechanical": {"positions": 8},
                "familyDetails": {k: v for k, v in fd.items() if v is not None}}}}}


def _fc_lan(**kw):
    base = dict(excitationPort="TD", responsePort="J1-J2", conditions={"referenceImpedance": 100.0},
                xData=[1.0e6, 1.0e7, 1.0e8], yData=[0.6, 0.4, 1.0])
    base.update(kw)
    return _fc_il(**base)


def test_frequency_curve_rf_filter_valid(peas_validator):
    assert_valid(peas_validator, _fc_rf_filter([
        _fc_il(),
        _fc_il(quantity="returnLoss", responsePort=None, yData=[25.0, 15.0, 1.0]),
        _fc_il(quantity="impedance", unit="Ohm", responsePort=None, conditions=None, yData=[50.0, 45.0, 5.0]),
    ]))


def test_frequency_curve_lan_jack_valid(peas_validator):
    assert_valid(peas_validator, _fc_lan_jack([
        _fc_lan(),
        _fc_lan(quantity="crosstalk", excitationPort="TX", responsePort="RX"),
        _fc_lan(quantity="commonModeRejection"),
    ]))


@pytest.mark.parametrize("curve", [
    pytest.param(_fc_il(quantity="crosstalk"), id="crosstalk-on-filter"),
    pytest.param(_fc_il(quantity="s21"), id="unknown-quantity"),
    pytest.param(_fc_il(unit="Ohm"), id="unit-mismatch"),
    pytest.param(_fc_il(conditions=None), id="dB-without-conditions"),
    pytest.param(_fc_il(conditions={"temperature": 20.0}), id="dB-without-reference-impedance"),
    pytest.param(_fc_il(responsePort=None), id="transfer-without-response-port"),
    pytest.param(_fc_il(quantity="returnLoss", responsePort="OUT"), id="reflection-with-response-port"),
    pytest.param(_fc_il(xData=[0.0, 9.15e8, 1.83e9]), id="zero-frequency"),
    pytest.param(_fc_il(xData=[9.15e8], yData=[0.4]), id="one-point"),
    pytest.param(_fc_il(basis="guaranteed"), id="unknown-basis"),
    pytest.param(_fc_il(yLabel="IL [dB]"), id="extra-key"),
    pytest.param(_fc_il(conditions={"referenceImpedance": 50.0, "voltage": 1.0}), id="unknown-condition"),
    pytest.param(_fc_il(quantity="impedance", unit="Ohm", responsePort=None, conditions=None,
                        yData=[50.0, -1.0, 5.0]), id="negative-impedance"),
])
def test_frequency_curve_rf_filter_invalid(peas_validator, curve):
    assert_invalid(peas_validator, _fc_rf_filter([curve]))


@pytest.mark.parametrize("doc", [
    pytest.param(_fc_lan_jack([_fc_lan(quantity="impedance", unit="Ohm", responsePort=None)]), id="impedance-on-jack"),
    pytest.param(_fc_lan_jack([_fc_lan()], interfaceStandard="USB-C"), id="not-rj45"),
    pytest.param(_fc_lan_jack([_fc_lan()], integratedMagnetics=None), id="magnetics-unstated"),
    pytest.param(_fc_lan_jack([_fc_lan()], integratedMagnetics=False), id="no-magnetics"),
    pytest.param(_fc_lan_jack([]), id="empty-array"),
    pytest.param(_fc_lan_jack([_fc_lan(), _fc_lan()]), id="duplicate-curve"),
])
def test_frequency_curve_lan_jack_invalid(peas_validator, doc):
    assert_invalid(peas_validator, doc)

# --- outputs: where the results at an operating point come from --------------------------

def _results(doc, **fields):
    name = doc["inputs"]["operatingPoints"][0]["name"]
    doc["outputs"] = {"operatingPoints": [{"name": name, "efficiency": 0.95, **fields}]}
    return doc


@pytest.mark.parametrize("fields,valid", [
    ({}, True),
    ({"origin": "simulation", "methodUsed": "ngspice transient"}, True),
    ({"origin": "simulation"}, False),
    ({"methodUsed": "ngspice transient"}, False),
    ({"origin": "guess", "methodUsed": "x"}, False),
])
def test_result_origin_and_method_stated_together(tas_validator, flyback_doc, fields, valid):
    (assert_valid if valid else assert_invalid)(tas_validator, _results(flyback_doc, **fields))


# --- stimulus.operatingPoints: one set of drives per operating point ---------------------

def _split_duty_by_point(doc):
    """The synchronous buck with its own duties at each input voltage: two stimuli per switch,
    one pair for the nominal and maximum input, one for the minimum."""
    low = json.loads(json.dumps(doc["simulation"]["stimulus"]))
    for st in doc["simulation"]["stimulus"]:
        st["operatingPoints"] = ["full_load_Vin_nom", "full_load_Vin_max"]
    for st, duty, phase in zip(low, (0.52, 1 - 0.52 - 2 * 0.01), (0.0, (0.52 + 0.01) * 360)):
        st["operatingPoints"] = ["full_load_Vin_min"]
        st["waveform"].update(dutyCycle=duty, phase=phase)
    doc["simulation"]["stimulus"] += low
    return low


def test_stimuli_per_operating_point_ok(tas_validator, sync_buck_doc):
    _split_duty_by_point(sync_buck_doc)
    assert_valid(tas_validator, sync_buck_doc)
    codes, errs = _codes(sync_buck_doc)
    assert errs == [], errs


@pytest.mark.parametrize("points", [[], ["full_load_Vin_min", "full_load_Vin_min"], [""], "all"])
def test_stimulus_operating_points_bad_list_rejected(tas_validator, sync_buck_doc, points):
    sync_buck_doc["simulation"]["stimulus"][0]["operatingPoints"] = points
    assert_invalid(tas_validator, sync_buck_doc)


def test_topology_stimulus_unknown_operating_point_refused(sync_buck_doc):
    sync_buck_doc["simulation"]["stimulus"][0]["operatingPoints"] = ["half_load"]
    codes, errs = _codes(sync_buck_doc)
    assert "stimulusOperatingPointUnknown" in codes, errs


@pytest.mark.parametrize("points", [["full_load_Vin_min", "full_load_Vin_nom"], None])
def test_topology_switch_driven_twice_at_one_point_refused(sync_buck_doc, points):
    low = _split_duty_by_point(sync_buck_doc)
    if points is None:
        del low[0]["operatingPoints"]   # absent: every operating point
    else:
        low[0]["operatingPoints"] = points
    codes, errs = _codes(sync_buck_doc)
    assert "switchStimulusTwice" in codes, errs


def test_topology_group_checked_at_each_operating_point(sync_buck_doc):
    # The overlap exists at the minimum input only.
    low = _split_duty_by_point(sync_buck_doc)
    low[1]["waveform"]["phase"] = 0.0
    codes, errs = _codes(sync_buck_doc)
    assert codes == ["complementOverlap"], errs
    assert "full_load_Vin_min" in errs[0]


def test_topology_node_stimulus_per_operating_point(flyback_doc):
    names = [op["name"] for op in flyback_doc["inputs"]["operatingPoints"]]
    a, b = _add_node_stim(flyback_doc), _add_node_stim(flyback_doc, value=1.0)
    a["operatingPoints"], b["operatingPoints"] = [names[0]], [names[1]]
    codes, errs = _codes(flyback_doc)
    assert errs == [], errs
    b["operatingPoints"] = names[:2]
    codes, errs = _codes(flyback_doc)
    assert codes == ["nodeStimulusTargetTwice"], errs


# --- eventWaveform: edges decided by the circuit -----------------------------------------

def _timed(component, edge, delay):
    return {"kind": "timed", "after": {"component": component, "edge": edge}, "delay": delay}


def _event_wave(on, off, initial="on"):
    return {"type": "event", "initialState": initial, "turnOn": on, "turnOff": off,
            "onLevel": 5.0, "offLevel": 0.0, "reference": {"kind": "ground"}}


def _critical_conduction(doc):
    """The synchronous buck in critical conduction: Q1 has a 1 us on-time and turns on 20 ns
    after Q2 turns off; Q2 turns on 20 ns after Q1 turns off, and off when the inductor current
    into L1 pin 1 falls to zero."""
    _stim(doc, "Q1")["waveform"] = _event_wave(_timed("Q2", "turnOff", 2e-8),
                                               _timed("Q1", "turnOn", 1e-6))
    zero = {"kind": "crossing", "sense": {"kind": "pinCurrent", "component": "L1", "pin": "1"},
            "direction": "falling", "level": 0.0, "delay": 0.0, "maximumWait": 2e-5}
    _stim(doc, "Q2")["waveform"] = _event_wave(_timed("Q1", "turnOff", 2e-8), zero, "off")
    return _stim(doc, "Q1")["waveform"], _stim(doc, "Q2")["waveform"]


def _valley(doc):
    """Q1 turns on by itself, 100 ns after its drain-source voltage falls through 1 V."""
    q1, _ = _critical_conduction(doc)
    q1["turnOn"] = {"kind": "crossing", "direction": "falling", "level": 1.0, "delay": 1e-7,
                    "maximumWait": 2e-5, "sense": {"kind": "pinVoltage", "component": "Q1",
                                                   "pin": "D", "returnPin": "S"}}
    return q1


def test_event_drives_ok(tas_validator, sync_buck_doc):
    _critical_conduction(sync_buck_doc)
    assert_valid(tas_validator, sync_buck_doc)
    errs, notes = _validate_topology().validate_tas(sync_buck_doc)
    assert errs == [], errs
    assert not any("overlap" in n for n in notes), notes


def test_event_valley_turn_on_ok_with_a_note(tas_validator, sync_buck_doc):
    _valley(sync_buck_doc)
    assert_valid(tas_validator, sync_buck_doc)
    errs, notes = _validate_topology().validate_tas(sync_buck_doc)
    assert errs == [], errs
    assert any("overlap depends on the circuit" in n for n in notes), notes


@pytest.mark.parametrize("field", ["initialState", "turnOn", "turnOff", "onLevel", "offLevel", "reference"])
def test_event_missing_field_rejected(tas_validator, sync_buck_doc, field):
    q1, _ = _critical_conduction(sync_buck_doc)
    del q1[field]
    assert_invalid(tas_validator, sync_buck_doc)


@pytest.mark.parametrize("field", ["sense", "direction", "level", "delay", "maximumWait"])
def test_event_crossing_missing_field_rejected(tas_validator, sync_buck_doc, field):
    _, q2 = _critical_conduction(sync_buck_doc)
    del q2["turnOff"][field]
    assert_invalid(tas_validator, sync_buck_doc)


def test_event_with_a_frequency_rejected(tas_validator, sync_buck_doc):
    q1, _ = _critical_conduction(sync_buck_doc)
    q1["frequency"] = 500000
    assert_invalid(tas_validator, sync_buck_doc)


def _q1_clock(doc):
    _critical_conduction(doc)[0]["turnOn"] = _timed("Q1", "turnOff", 1e-6)


def _equal_levels(doc):
    _critical_conduction(doc)[0]["onLevel"] = 0.0


def _after_unknown(doc):
    _critical_conduction(doc)[0]["turnOn"] = _timed("Q9", "turnOff", 0.0)


def _after_undriven(doc):
    _critical_conduction(doc)[0]["turnOn"] = _timed("D1", "turnOff", 0.0)


def _sense_unknown_component(doc):
    _critical_conduction(doc)[1]["turnOff"]["sense"]["component"] = "L9"


def _sense_unknown_pin(doc):
    _critical_conduction(doc)[1]["turnOff"]["sense"]["pin"] = "9"


def _return_pin_unknown(doc):
    _valley(doc)["turnOn"]["sense"]["returnPin"] = "X"


def _both_on(doc):
    _critical_conduction(doc)[1]["initialState"] = "on"


def _event_against_pwm(doc):
    pwm = dict(_stim(doc, "Q1")["waveform"])
    _critical_conduction(doc)
    _stim(doc, "Q1")["waveform"] = pwm


@pytest.mark.parametrize("change,code", [
    (_q1_clock, "eventIsAClock"),
    (_equal_levels, "levelsEqual"),
    (_after_unknown, "eventUnknownComponent"),
    (_after_undriven, "eventAfterUndriven"),
    (_sense_unknown_component, "eventUnknownComponent"),
    (_sense_unknown_pin, "eventUnknownPin"),
    (_return_pin_unknown, "eventUnknownPin"),
    (_both_on, "complementOverlap"),
    (_event_against_pwm, "complementDriveMismatch"),
])
def test_topology_event_refused(tas_validator, sync_buck_doc, change, code):
    change(sync_buck_doc)
    assert_valid(tas_validator, sync_buck_doc)   # the schema alone cannot see it
    codes, errs = _codes(sync_buck_doc)
    assert code in codes, errs


def test_topology_event_after_a_switch_driven_at_other_points_refused(sync_buck_doc):
    _critical_conduction(sync_buck_doc)
    _stim(sync_buck_doc, "Q2")["operatingPoints"] = ["full_load_Vin_min"]
    codes, errs = _codes(sync_buck_doc)
    assert codes.count("eventAfterUndriven") == 2, errs   # at Vin_nom and Vin_max


def _third_switch(doc, wave):
    _critical_conduction(doc)
    _add_switch(doc, "Q3")
    doc["simulation"]["stimulus"].append(
        {"stage": "power_stage", "component": "Q3", "signal": "gate", "waveform": wave})
    _group(doc, "S1")["members"].append({"stage": "power_stage", "component": "Q3"})


@pytest.mark.parametrize("wave,ok", [
    (_event_wave(_timed("Q1", "turnOn", 0.0), _timed("Q1", "turnOff", 0.0)), True),    # follows Q1
    (_event_wave(_timed("Q2", "turnOff", 2e-8), _timed("Q3", "turnOn", 1e-6)), True),  # same events
    (_event_wave(_timed("Q1", "turnOn", 1e-8), _timed("Q1", "turnOff", 0.0)), False),  # 10 ns late
    (_event_wave(_timed("Q1", "turnOn", 0.0), _timed("Q1", "turnOff", 0.0), "off"), False),
])
def test_topology_event_group_members_move_together(sync_buck_doc, wave, ok):
    _third_switch(sync_buck_doc, wave)
    codes, errs = _codes(sync_buck_doc)
    assert ("groupDriveMismatch" not in codes) == ok, errs
    if ok:
        assert errs == [], errs


@pytest.mark.parametrize("beside", [False, True])
def test_topology_event_members_following_only_each_other_refused(sync_buck_doc, beside):
    _third_switch(sync_buck_doc, _event_wave(_timed("Q1", "turnOn", 0.0), _timed("Q1", "turnOff", 0.0)))
    _stim(sync_buck_doc, "Q1")["waveform"] = _event_wave(_timed("Q3", "turnOn", 0.0),
                                                         _timed("Q3", "turnOff", 0.0))
    if beside:   # a member with a drive of its own does not make the ring decided
        _add_switch(sync_buck_doc, "Q4")
        sync_buck_doc["simulation"]["stimulus"].append(
            {"stage": "power_stage", "component": "Q4", "signal": "gate",
             "waveform": _event_wave(_timed("Q2", "turnOff", 2e-8), _timed("Q4", "turnOn", 1e-6))})
        _group(sync_buck_doc, "S1")["members"].append({"stage": "power_stage", "component": "Q4"})
    codes, errs = _codes(sync_buck_doc)
    assert "groupDriveMismatch" in codes, errs
