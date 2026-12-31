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


# ---------------------------------------------------------------------------
# SAS 126f669: currentRatingPoint.limitedBy (silicon | package) and the point without a
# temperature (test_crk_*). The gate accepts the schema's shape and enforces what the
# schema cannot state: one point per (temperature, reference, limitedBy) at EVERY
# temperature and among the points without one, a reference only beside a temperature,
# limitedBy only from the enum, and the unit bound on every point's value.
#
# Printed figures: onsemi FDB016N04AL7 (306 A silicon at T_C = 25 C, 216 A silicon at
# 100 C, 160 A package at 25 C), onsemi FDB8870 (160 A at 25 C; note 1 "Package current
# limitation is 80A"), AOS AOT1404L (220 A at 25 C, 157 A at 100 C, note G "limited by
# package is 120A"), onsemi FDB088N08 (silicon 85 A, package 120 A at 25 C). Each rule
# has an accepted list and a mutation of exactly that rule. A refusal is identified by
# its rule number (5), never by its text.
# ---------------------------------------------------------------------------
CRK_FDB016 = [{"value": 306, "temperature": 25, "limitedBy": "silicon"},
              {"value": 216, "temperature": 100, "limitedBy": "silicon"},
              {"value": 160, "temperature": 25, "limitedBy": "package"}]
CRK_FDB8870 = [{"value": 160, "temperature": 25}, {"value": 80, "limitedBy": "package"}]
CRK_AOT1404L = [{"value": 220, "temperature": 25}, {"value": 157, "temperature": 100},
                {"value": 120, "limitedBy": "package"}]
CRK_FDB088N08 = [{"value": 85, "temperature": 25, "limitedBy": "silicon"},
                 {"value": 120, "temperature": 25, "limitedBy": "package"}]


def _crk_rules(points, key="continuousDrainCurrent"):
    """Rule numbers of the refusals the mosfets gate gives an N-channel part with this list."""
    return [r.rule for r in _offer("mosfets.ndjson", _mos("TESTCRK", **{key: points}))]


@pytest.mark.parametrize("points", [CRK_FDB016, CRK_FDB8870, CRK_AOT1404L, CRK_FDB088N08],
                         ids=["FDB016N04AL7", "FDB8870", "AOT1404L", "FDB088N08"])
@pytest.mark.parametrize("key", ["continuousDrainCurrent", "bodyDiodeContinuousCurrent"])
def test_crk_printed_lists_accepted(points, key):
    assert _crk_rules(points, key) == []


def test_crk_one_point_per_temperature_reference_and_kind_at_every_temperature():
    extra = {"value": 200, "temperature": 100, "limitedBy": "silicon"}
    # FDB016N04AL7 already holds a silicon figure at 100 C (216 A): a second one is refused,
    # at a temperature where the schema cannot state the rule...
    assert _crk_rules(CRK_FDB016 + [extra]) == [5]
    # ...also when it repeats the value, and when it spells the reference out (absent = case).
    assert _crk_rules(CRK_FDB016 + [dict(extra, value=216)]) == [5]
    assert _crk_rules(CRK_FDB016 + [dict(extra, reference="case")]) == [5]
    assert _crk_rules(CRK_FDB016 + [dict(extra, temperature=100.0)]) == [5]
    # The same extra point as another kind, at another reference or at another temperature
    # is a different point: accepted.
    assert _crk_rules(CRK_FDB016 + [dict(extra, limitedBy="package")]) == []
    assert _crk_rules(CRK_FDB016 + [{"value": 200, "temperature": 100}]) == []
    assert _crk_rules(CRK_FDB016 + [dict(extra, reference="heatsink")]) == []
    assert _crk_rules(CRK_FDB016 + [dict(extra, temperature=125)]) == []


def test_crk_one_point_without_temperature_per_kind():
    assert _crk_rules(CRK_FDB8870 + [{"value": 90, "limitedBy": "package"}]) == [5]
    assert _crk_rules(CRK_FDB8870 + [{"value": 80, "limitedBy": "package"}]) == [5]
    # another kind without temperature is another point
    assert _crk_rules(CRK_FDB8870 + [{"value": 90, "limitedBy": "silicon"}]) == []
    assert _crk_rules(CRK_FDB8870 + [{"value": 90}]) == []
    assert _crk_rules(CRK_FDB8870 + [{"value": 90}, {"value": 95}]) == [5]
    # a package figure WITH a temperature beside the one without is another point
    assert _crk_rules(CRK_FDB8870 + [{"value": 120, "temperature": 25, "limitedBy": "package"}]) == []


def test_crk_a_silicon_package_pair_is_accepted_whichever_is_larger():
    assert _crk_rules(CRK_FDB088N08) == []                       # package 120 A above silicon 85 A
    assert _crk_rules(list(reversed(CRK_FDB088N08))) == []
    assert _crk_rules([dict(CRK_FDB088N08[0], limitedBy="package"), CRK_FDB088N08[1]]) == [5]


def test_crk_reference_only_beside_a_temperature():
    assert _crk_rules(CRK_FDB8870) == []      # the point without temperature, no reference
    assert _crk_rules([CRK_FDB8870[0], dict(CRK_FDB8870[1], reference="case")]) == [5]
    assert _crk_rules([CRK_FDB8870[0], dict(CRK_FDB8870[1], reference="heatsink")]) == [5]
    assert _crk_rules([CRK_FDB8870[0], {"value": 80, "reference": "junction"}]) == [5]
    # beside a temperature the same reference is accepted
    assert _crk_rules([CRK_FDB8870[0], dict(CRK_FDB8870[1], reference="heatsink",
                                            temperature=45)]) == []


@pytest.mark.parametrize("kind", ["bondwire", "Package", "", None, 1])
def test_crk_unknown_limited_by_raises(kind):
    # Like an unknown reference: the gate cannot judge a figure whose kind it cannot place.
    with pytest.raises(ValueError):
        _crk_rules([CRK_FDB8870[0], {"value": 80, "limitedBy": kind}])
    with pytest.raises(ValueError):
        _crk_rules([dict(CRK_FDB016[0], limitedBy=kind)] + CRK_FDB016[1:])


def test_crk_absent_temperature_is_accepted_null_or_kelvin_is_not():
    assert _crk_rules([CRK_FDB8870[0], {"value": 80, "limitedBy": "package"}]) == []
    assert _crk_rules([CRK_FDB8870[0], {"value": 80, "limitedBy": "package",
                                        "temperature": None}]) == [5]
    assert _crk_rules([CRK_FDB8870[0], {"value": 80, "limitedBy": "package",
                                        "temperature": 298.15}]) == [5]


def test_crk_unit_bound_applies_to_every_point():
    # 80 A written in uA, on a labelled point with and without a temperature.
    for slipped in ({"value": 8.0e7, "limitedBy": "package"},
                    {"value": 8.0e7, "temperature": 100, "limitedBy": "package"},
                    {"value": 8.0e7, "temperature": 25, "limitedBy": "silicon"}):
        rules = _crk_rules([CRK_FDB8870[0], slipped])
        assert rules and set(rules) == {5}
        assert _crk_rules([CRK_FDB8870[0], dict(slipped, value=80)]) == []
    # zero is no rating on any shape
    assert _crk_rules([CRK_FDB8870[0], {"value": 0, "limitedBy": "package"}]) == [5]


def test_crk_unit_bound_and_point_rules_reach_a_die():
    def rec(points):
        r = _mos("TESTCRKDIE", continuousDrainCurrent=10.0)
        r["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["dies"] = [
            {"electrical": {"continuousDrainCurrent": points,
                            "bodyDiodeContinuousCurrent": points}}]
        return [x.rule for x in _offer("mosfets.ndjson", r)]
    assert rec(CRK_FDB8870) == []
    slipped = rec([CRK_FDB8870[0], {"value": 8.0e7, "limitedBy": "package"}])
    assert slipped and set(slipped) == {5}
    assert rec(CRK_FDB8870 + [{"value": 90, "limitedBy": "package"}]) == [5, 5]  # both fields


def test_crk_sign_follows_the_channel_on_every_point():
    p_list = [{"value": -60, "temperature": 25, "limitedBy": "silicon"},
              {"value": -40, "temperature": 25, "limitedBy": "package"},
              {"value": -35, "limitedBy": "package"}]
    ok = _pmos("TESTCRKP", continuousDrainCurrent=p_list)
    assert _offer("mosfets.ndjson", ok) == []
    for i in range(3):
        flipped = [dict(q, value=-q["value"]) if j == i else q for j, q in enumerate(p_list)]
        rules = [r.rule for r in _offer("mosfets.ndjson", _pmos("TESTCRKP", continuousDrainCurrent=flipped))]
        assert rules == [5]
    # an N-channel part: a negative package limit without temperature is refused
    assert _crk_rules([CRK_FDB8870[0], {"value": -80, "limitedBy": "package"}]) == [5]


def test_crk_module_switch_lists():
    ok = _module("TESTCRKMOD", continuousDrainCurrent=CRK_FDB016,
                 bodyDiodeContinuousCurrent=CRK_FDB8870)
    assert _offer("modules.ndjson", ok) == []
    bad = _module("TESTCRKMOD", continuousDrainCurrent=CRK_FDB016 + [
        {"value": 200, "temperature": 100, "limitedBy": "silicon"}],
        bodyDiodeContinuousCurrent=CRK_FDB8870)
    assert [r.rule for r in _offer("modules.ndjson", bad)] == [5]
    bad = _module("TESTCRKMOD", continuousDrainCurrent=CRK_FDB016, bodyDiodeContinuousCurrent=[
        CRK_FDB8870[0], dict(CRK_FDB8870[1], reference="case")])
    assert [r.rule for r in _offer("modules.ndjson", bad)] == [5]
    slipped = _module("TESTCRKMOD", continuousCollectorCurrent=[
        {"value": 80, "temperature": 25, "limitedBy": "package"},
        {"value": 9.0e7, "limitedBy": "package"}])
    rules = [r.rule for r in _offer("modules.ndjson", slipped)]
    assert rules and set(rules) == {5}


def _crk_igbt(points):
    pn = "TESTCRKIGBT"
    return {"semiconductor": {"igbt": {"manufacturerInfo": {
        "name": "Test", "reference": pn,
        "datasheetUrl": "https://example.com/datasheet/%s.pdf" % pn,
        "datasheetInfo": {"part": {"partNumber": pn},
                          "electrical": {"collectorEmitterVoltage": 600.0,
                                         "continuousCollectorCurrent": points}}}}}}


def test_crk_igbt_bond_wire_figure_stored_as_package():
    # Synthetic figures in the shape Infineon prints as "value limited by bondwire".
    good = [{"value": 80.0, "temperature": 25.0, "limitedBy": "package"},
            {"value": 75.0, "temperature": 100.0},
            {"value": 90.0, "limitedBy": "package"}]
    assert _offer("igbts.ndjson", _crk_igbt(good)) == []
    two_at_100 = good + [{"value": 70.0, "temperature": 100.0}]
    assert [r.rule for r in _offer("igbts.ndjson", _crk_igbt(two_at_100))] == [5]
    with_ref = good[:2] + [dict(good[2], reference="case")]
    assert [r.rule for r in _offer("igbts.ndjson", _crk_igbt(with_ref))] == [5]
    with pytest.raises(ValueError):
        _offer("igbts.ndjson", _crk_igbt([dict(good[0], limitedBy="bondwire")] + good[1:]))
