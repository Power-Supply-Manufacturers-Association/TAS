"""The ingest gate's per-point checks on SAS current-rating lists (I_D, I_S, I_C):
value > 0, a degC rating temperature, and reference in case|heatsink|junction
(absent = case). An unknown reference raises: the gate cannot judge a rating whose
temperature it cannot place (Alf 2026-12-27, heatsink/junction reference landing)."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import ingest_gate as g  # noqa: E402


def _mos(pn, **el):
    base = {"drainSourceVoltage": 650.0, "onResistance": {"maximum": 0.07}}
    base.update(el)
    return {"semiconductor": {"mosfet": {"manufacturerInfo": {
        "name": "Test", "reference": pn,
        "datasheetUrl": "https://example.com/datasheet/%s.pdf" % pn,
        "datasheetInfo": {"part": {"partNumber": pn, "subType": "nChannel"},
                          "electrical": base}}}}}


def _module(pn, **sw):
    return {"semiconductor": {"module": {"manufacturerInfo": {
        "name": "Test", "reference": pn,
        "datasheetUrl": "https://example.com/datasheet/%s.pdf" % pn,
        "datasheetInfo": {"part": {"partNumber": pn},
                          "electrical": {"switch": dict(drainSourceVoltage=1200.0, **sw)}}}}}}


def _body(rec):
    (kind, body), = rec["semiconductor"].items()
    return body


def _offer(cat, rec):
    gate = g.IngestGate(cat, validate=False)
    return gate.offer(rec)


LMG = [{"value": 40.0, "temperature": 25.0, "reference": "junction"},
       {"value": 30.0, "temperature": 100.0, "reference": "junction"}]


def test_junction_points_accepted():
    assert _offer("mosfets.ndjson", _mos("TESTLMG1", continuousDrainCurrent=LMG)) == []


def test_heatsink_body_diode_points_accepted_on_module():
    rec = _module("TESTXHP1", continuousDrainCurrent=[{"value": 1000.0, "temperature": 45.0,
                                                       "reference": "heatsink"}],
                  bodyDiodeContinuousCurrent=[{"value": 870.0, "temperature": 45.0,
                                               "reference": "heatsink"}])
    assert _offer("modules.ndjson", rec) == []


def test_absent_reference_is_case():
    assert g.check_current_points(_body(_mos(
        "TESTMOS2", continuousDrainCurrent=[{"value": 20.0, "temperature": 25.0}]))) == []


def _pmos(pn, **el):
    rec = _mos(pn, drainSourceVoltage=-30.0, **el)
    rec["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]["subType"] = "pChannel"
    return rec


def test_zero_value_refused():
    rec = _mos("TESTMOS3", continuousDrainCurrent=[{"value": 0.0, "temperature": 25.0}])
    assert any("value" in str(r) for r in g.check_current_points(_body(rec), signed_by_channel=True))


# Points keep the printed sign, as the bare value does (Alf 2026-12-27): negative on a
# P-channel part, positive on an N-channel one.
def test_n_channel_negative_point_refused():
    rec = _mos("TESTMOS3N", continuousDrainCurrent=[{"value": -5.0, "temperature": 25.0}])
    assert any("value" in str(r) for r in _offer("mosfets.ndjson", rec))


def test_p_channel_negative_points_accepted():
    rec = _pmos("TESTPMOS1", continuousDrainCurrent=[{"value": -20.0, "temperature": 25.0},
                                                      {"value": -14.0, "temperature": 100.0}],
                bodyDiodeContinuousCurrent=[{"value": -20.0, "temperature": 25.0}])
    assert _offer("mosfets.ndjson", rec) == []


@pytest.mark.parametrize("field", ["continuousDrainCurrent", "bodyDiodeContinuousCurrent"])
def test_p_channel_positive_point_refused(field):
    rec = _pmos("TESTPMOS2", **{field: [{"value": 20.0, "temperature": 25.0}]})
    if field != "continuousDrainCurrent":
        rec["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"][
            "continuousDrainCurrent"] = -20.0
    assert any("pChannel" in str(r) for r in _offer("mosfets.ndjson", rec))


def test_no_channel_stated_either_sign_accepted():
    rec = _mos("TESTMOS6", continuousDrainCurrent=[{"value": -5.0, "temperature": 25.0}])
    del rec["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]["subType"]
    assert g.check_current_points(_body(rec), signed_by_channel=True) == []


def test_module_negative_point_refused():
    rec = _module("TESTXHP4", continuousDrainCurrent=[{"value": -100.0, "temperature": 25.0}])
    assert any("value" in str(r) for r in _offer("modules.ndjson", rec))


@pytest.mark.parametrize("t", [298.15, -100.0, None])
def test_implausible_temperature_refused(t):
    rec = _mos("TESTMOS4", bodyDiodeContinuousCurrent=[{"value": 10.0, "temperature": t}])
    assert any("temperature" in str(r) for r in g.check_current_points(_body(rec)))


def test_module_point_temperature_refused_through_gate():
    rec = _module("TESTXHP2", bodyDiodeContinuousCurrent=[{"value": 870.0, "temperature": 318.15,
                                                           "reference": "heatsink"}])
    assert any("temperature" in str(r) for r in _offer("modules.ndjson", rec))


def test_unknown_reference_raises():
    rec = _mos("TESTMOS5", continuousDrainCurrent=[{"value": 20.0, "temperature": 25.0,
                                                    "reference": "ambient"}])
    with pytest.raises(ValueError, match="reference"):
        _offer("mosfets.ndjson", rec)


def test_unknown_reference_raises_on_module_body_diode():
    rec = _module("TESTXHP3", bodyDiodeContinuousCurrent=[{"value": 870.0, "temperature": 45.0,
                                                           "reference": "Heatsink"}])
    with pytest.raises(ValueError, match="reference"):
        _offer("modules.ndjson", rec)


def test_p_channel_bare_body_diode_current_still_accepted():
    rec = _mos("TESTMOSP", continuousDrainCurrent=-10.0, bodyDiodeContinuousCurrent=-10.0)
    rec["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]["subType"] = "pChannel"
    rec["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["drainSourceVoltage"] = -30.0
    assert not any("bodyDiode" in str(r) for r in _offer("mosfets.ndjson", rec))
