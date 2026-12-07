"""Rules 9 and 10 of the ingest gate (Alf approved 2026-12-07,
docs/proposals/curves_pricebreaks_2026-12-07): what JSON Schema cannot compare.

Rule 9: the members of a PEAS curveFamily state different conditions (the schema only
rejects exact copies). Rule 10: a distributorInfo.priceBreaks list ascends strictly in
quantity and quotes one currency. Every assertion is on Refusal.rule (a CurveRule or
PriceBreakRule), never on message text.
"""
import copy
import json
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "scripts"))
from ingest_gate import CurveRule, IngestGate, PriceBreakRule  # noqa: E402

EXAMPLE_18 = REPO.parent / "SAS" / "examples" / "18_diode_vf_family_vs_3c12et07s2l_m3.json"

VF = {"xLabel": "Forward current [A]", "xData": [1, 10],
      "yLabel": "Forward voltage [V]", "yData": [1.0, 1.3]}


def diode(curves=None, dists=None, pn="VS-TEST1"):
    di = {"part": {"partNumber": pn}, "electrical": {}}
    if curves is not None:
        di["curves"] = curves
    body = {"manufacturerInfo": {"name": "Vishay", "reference": pn,
                                 "datasheetUrl": "https://example.com/ds/%s.pdf" % pn,
                                 "datasheetInfo": di}}
    if dists is not None:
        body["distributorsInfo"] = dists
    return {"semiconductor": {"diode": body}}


def member(t, **extra):
    return {**VF, **extra, "conditions": {"temperature": t}}


def rules(refusals):
    return sorted(str(r.rule) for r in refusals)


def offer(rec, validate=False):
    return IngestGate("diodes.ndjson", validate=validate).offer(rec)


def tiers(*qs, currency="USD"):
    return [{"quantity": q, "unitPrice": 1.0 / q, "currency": currency} for q in qs]


# -- rule 9: curve families -----------------------------------------------------------

def test_family_with_distinct_conditions_passes():
    rec = diode({"forwardVoltageVsCurrent": [member(25), member(175, yData=[0.8, 1.6])]})
    assert offer(rec) == []


def test_single_curve_slot_is_untouched():
    assert offer(diode({"forwardVoltageVsCurrent": {**VF, "conditions": {"temperature": 25}}})) == []


def test_family_with_repeated_conditions_refused():
    rec = diode({"forwardVoltageVsCurrent": [member(25), member(25, yData=[0.9, 1.4])]})
    assert rules(offer(rec)) == [CurveRule.SAME_CONDITIONS]


def test_int_and_float_condition_are_the_same_condition():
    rec = diode({"forwardVoltageVsCurrent": [member(25), member(25.0, yData=[0.9, 1.4])]})
    assert rules(offer(rec)) == [CurveRule.SAME_CONDITIONS]


def test_three_members_one_repeat_refused_once():
    rec = diode({"forwardVoltageVsCurrent": [member(25), member(125, yData=[0.9, 1.4]),
                                             member(125, yData=[0.85, 1.5])]})
    assert rules(offer(rec)) == [CurveRule.SAME_CONDITIONS]


def test_members_differing_in_a_second_condition_pass():
    a = {**VF, "conditions": {"temperature": 25, "gateSourceVoltage": 4.5}}
    b = {**VF, "yData": [0.9, 1.1], "conditions": {"temperature": 25, "gateSourceVoltage": 10}}
    assert offer(diode({"forwardVoltageVsCurrent": [a, b]})) == []


def test_live_example_18_passes_the_schema_and_rule_9():
    # VS-3C12ET07S2L-M3 Figure 1: five Tj curves. Validated (rule 6) against the landed schema.
    rec = {"semiconductor": json.loads(EXAMPLE_18.read_text())}
    got = rules(offer(rec, validate=True))
    assert "6" not in got and CurveRule.SAME_CONDITIONS not in got, got


def test_example_18_with_a_repeated_tj_refused():
    rec = {"semiconductor": json.loads(EXAMPLE_18.read_text())}
    fam = rec["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["curves"][
        "forwardVoltageVsCurrent"]
    fam[4]["conditions"] = copy.deepcopy(fam[3]["conditions"])     # 175 C relabelled 150 C
    assert CurveRule.SAME_CONDITIONS in rules(offer(rec))


# -- rule 10: price breaks ------------------------------------------------------------

def test_ascending_one_currency_passes():
    assert offer(diode(dists=[{"name": "Texas Instruments",
                               "priceBreaks": tiers(1, 100, 250, 1000)}])) == []


def test_one_tier_passes():
    assert offer(diode(dists=[{"name": "Texas Instruments", "priceBreaks": tiers(1000)}])) == []


@pytest.mark.parametrize("qs", [(1, 100, 100, 1000), (1, 250, 100, 1000), (1000, 1)])
def test_not_strictly_ascending_refused(qs):
    assert rules(offer(diode(dists=[{"name": "Mouser", "priceBreaks": tiers(*qs)}]))) == [
        PriceBreakRule.NOT_ASCENDING]


def test_mixed_currency_refused():
    t = tiers(1, 100) + tiers(1000, currency="EUR")
    assert rules(offer(diode(dists=[{"name": "Mouser", "priceBreaks": t}]))) == [
        PriceBreakRule.MIXED_CURRENCY]


def test_lists_are_judged_per_distributor():
    # Two distributors, each ascending in its own currency: two lists, two currencies, fine.
    rec = diode(dists=[{"name": "Mouser", "priceBreaks": tiers(1, 10)},
                       {"name": "Farnell", "priceBreaks": tiers(1, 10, currency="EUR")}])
    assert offer(rec) == []
