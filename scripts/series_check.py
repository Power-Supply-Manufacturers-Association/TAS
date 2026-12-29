#!/usr/bin/env python3
"""Series-level consistency check for magnetics rows (Alf approved 2026-12-29).

FLAGS ONLY. Every finding is SUSPICIOUS: it names rows a person should re-read
against the datasheet. Nothing here refuses a row or changes a value.

Why: Sumida rows with wrong values passed Blade Runner. Each value was plausible
on its own (no dimensions, so the size checks were skipped; size-free bounds are
wide), but the rows of one series disagreed with each other: inductance stored
1000x too low on some value codes, rated current stored 100x too high on others.
Blade Runner sees one part at a time and cannot see that; a series can.

Rows are grouped by (manufacturer, series, size, part-number template). Size is
the stored length x width x height (0.1 mm), else the caseCode. The template is
the part number with its value code ('-101K', '-4R7M', '-R47N') replaced by '*',
or the code between letters (Murata LQW15AN1N5C00) and its next letter replaced,
or, for a part number ending in three digits (Wuerth), its stem without them.
A row with neither a template nor (series and size) is not grouped. Only
single-entry `inductor` rows take part.

Two rules, each with a fixed code (SeriesRule); callers switch on the code:

NONMONOTONIC  Within a group, a power inductor's DC resistance rises with
              inductance and its saturation and rated currents fall. Sorted by
              stored inductance, the rows a group keeps are the largest set in
              which no value runs AGAINST that order by more than TREND_FACTOR.
              A row outside that set is flagged. When that set is not a strict
              majority of the group, the series cannot say which rows are wrong
              and every row breaking the order with another is flagged
              (INCONSISTENT).

VALUE_CODE    The template's value code states the inductance: three digits,
              EIA style (101 = 10 x 10^1), or R as the decimal point (4R7).
              Whether a unit is uH or nH is the vendor's convention, so it is
              taken from the data, never assumed: the group's own convention when
              >= CODE_GROUP_SHARE of its coded rows agree on one, else the
              manufacturer's when >= CODE_MFR_SHARE of its coded rows in the
              input agree (at least CODE_MFR_MIN of them). A row whose inductance
              is more than CODE_FACTOR off its code under that convention is
              flagged. With no convention the code is not read at all: MIL dash
              numbers (M83446/6-102AJ) look like codes and are not.
              Codes with a leading zero (TDK NLV '015J' = 15 nH) are not EIA codes
              and are not read.

The factors were set on the live catalogue (2026-12-29, 95,896 grouped rows):
517 rows flagged; 19/19 known 1000x-low Sumida inductances flagged; 0 flags on
Coilcraft XAL/XGL/XEL/XFL, TDK SPM, Wuerth WE-MAPI/WE-LHMI; 1/1017 WE-PD,
1/1275 Bourns SRP. Consistently fabricated series (all values on one curve) are
invisible to it: 0/16 known fabricated Sumida CDRH8D28 rows.

CLI (read-only, streams the file):
    python3 scripts/series_check.py data/magnetics.ndjson [--tsv OUT]
"""
from __future__ import annotations

import argparse
import collections
import enum
import json
import math
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ingest_gate import (identity_of, manufacturer_key, manufacturer_of,  # noqa: E402
                         series_of, unwrap)

SEVERITY = "SUSPICIOUS"

MIN_GROUP = 4            # rows with the field, in one group, before a trend is read
TREND_FACTOR = 3.0       # a value may run against the series order by up to this
CODE_FACTOR = 10.0       # inductance vs its value code
CODE_GROUP_SHARE = 2 / 3  # coded rows of a group agreeing on uH or nH
CODE_MFR_SHARE = 0.98    # coded rows of a manufacturer agreeing on uH or nH
CODE_MFR_MIN = 50
SAME_L = math.log(1.02)  # inductances within 2 % are the same value
SNAP = math.log10(1.5)   # a code read as uH/nH when the ratio is within 1.5x

# DCR rises with L (+1); saturation and rated current fall (-1).
TREND_FIELDS = (("dcResistance", +1), ("saturationCurrentPeak", -1),
                ("ratedCurrent", -1))
CONVENTIONS = (("uH", 1e-6), ("nH", 1e-9))

_CODE = re.compile(r"-(R\d{2}|\dR\d{1,2}|\d{2}R\d?|[1-9]\d{2})([A-Z])")


class SeriesRule(enum.StrEnum):
    """Fixed codes of the series check. Tests and callers switch on these."""
    NONMONOTONIC = "MAG_SERIES_NONMONOTONIC"   # breaks the group's L order by > TREND_FACTOR
    INCONSISTENT = "MAG_SERIES_INCONSISTENT"   # group breaks its order, no majority to blame
    VALUE_CODE = "MAG_SERIES_VALUE_CODE"       # L > CODE_FACTOR off its value code


class SeriesFinding:
    __slots__ = ("rule", "part", "manufacturer", "field", "why", "line")
    severity = SEVERITY

    def __init__(self, rule, part, manufacturer, field, why, line=None):
        self.rule, self.part, self.manufacturer = rule, part, manufacturer
        self.field, self.why, self.line = field, why, line

    def __str__(self):
        return "[%s %s] %s: %s" % (self.severity, self.rule, self.part, self.why)

    __repr__ = __str__


def _num(v):
    return v if isinstance(v, (int, float)) and not isinstance(v, bool) and v > 0 else None


def _resolve(d):
    """nominal -> (min+max)/2 -> max -> min, or None (the PEAS resolver's order)."""
    if _num(d):
        return float(d)
    if not isinstance(d, dict):
        return None
    if _num(d.get("nominal")):
        return float(d["nominal"])
    lo, hi = _num(d.get("minimum")), _num(d.get("maximum"))
    if lo and hi:
        return (lo + hi) / 2
    return hi or lo


_INFIX = re.compile(r"(?<=[A-Z])(\d[NR]\d|[NR]\d{2}|\d{2}[NR]|\d{3})([A-Z])")


def infix_template(pn):
    """Template of a part number whose value code sits between letters (Murata
    LQW15AN1N5C00, TDK MLZ1608N100LT000): the code and the letter after it become
    '*'. Used to GROUP only (LQW15AN..00 and LQW15AN..80 are two builds); the code
    is never read as a value, since 'N' there is a unit, not a tolerance."""
    m = _INFIX.search(pn or "")
    return pn[:m.start(1)] + "*" + pn[m.end(2):] if m else None


def numeric_stem(pn):
    """A part number ending in three digits without a value code (Wuerth 74455133)
    keeps its value in those digits; the rest names the construction (74455 and
    74451 are two WE-PD builds of one size). None otherwise."""
    pn = pn or ""
    return "%s###" % pn[:-3] if len(pn) > 5 and pn[-3:].isdigit() else None


def value_code(pn):
    """(code value in vendor units, template) or (None, None)."""
    m = _CODE.search(pn or "")
    if not m:
        return None, None
    c = m.group(1)
    v = float(c.replace("R", ".")) if "R" in c else int(c[:2]) * 10 ** int(c[2])
    return v, pn[:m.start(1)] + "*" + pn[m.end(2):]


def row_of(body, line=None):
    """The fields the check reads, or None when the row does not take part."""
    mi = body.get("manufacturerInfo") if isinstance(body, dict) else None
    if not isinstance(mi, dict):
        return None
    di = mi.get("datasheetInfo") or {}
    el = di.get("electrical")
    if not isinstance(el, list) or len(el) != 1 or not isinstance(el[0], dict):
        return None
    e = el[0]
    if e.get("subtype") != "inductor":
        return None
    L = _resolve(e.get("inductance"))
    pn = identity_of(body)
    mfr = manufacturer_key(manufacturer_of(body))
    if not L or not pn or not mfr:
        return None
    dcr = e.get("dcResistance") if isinstance(e.get("dcResistance"), dict) else {}
    rc = e.get("ratedCurrents")
    mech = di.get("mechanical") if isinstance(di.get("mechanical"), dict) else {}
    dims = [_resolve(mech.get(k)) for k in ("length", "width", "height")]
    case = (di.get("part") or {}).get("caseCode")
    size = (tuple(round(x * 1e4) for x in dims) if all(dims)
            else (case if isinstance(case, str) and case.strip() else None))
    code, tmpl = value_code(pn)
    series = series_of(body)
    if tmpl is None and (series is None or size is None):
        return None
    return {"part": pn, "mfr": mfr, "name": manufacturer_of(body), "line": line,
            "key": (mfr, series, size, tmpl or infix_template(pn) or numeric_stem(pn)), "L": L, "code": code,
            "dcResistance": _num(dcr.get("nominal")) or _num(dcr.get("maximum")),
            "saturationCurrentPeak": _num(e.get("saturationCurrentPeak")),
            "ratedCurrent": _num(rc[0]) if isinstance(rc, list) and rc else None}


def _consistent_core(pts, t):
    """pts: [(x, y, i)] sorted by x, y oriented so it should not fall. The largest
    chain in which no later y is below an earlier one by more than t (same-x rows
    must agree within t both ways). Returns the set of i in it."""
    n = len(pts)
    best = [None] * n   # (length, running max y, running min y of the last x, prev)
    for j, (xj, yj, _) in enumerate(pts):
        cand = (1, yj, yj, None)
        for i in range(j):
            ln, mx, _mn, _p = best[i]
            if yj < mx - t:
                continue
            if abs(xj - pts[i][0]) <= SAME_L and yj > pts[i][1] + t:
                continue
            c = (ln + 1, max(mx, yj), yj, i)
            if c[0] > cand[0] or (c[0] == cand[0] and c[1] < cand[1]):
                cand = c
        best[j] = cand
    j = max(range(n), key=lambda k: (best[k][0], -best[k][1]))
    core = set()
    while j is not None:
        core.add(pts[j][2])
        j = best[j][3]
    return core


def _breaks(pts, i_pos, t):
    """True when the point at i_pos breaks the order with some other point."""
    xi, yi, _ = pts[i_pos]
    for k, (xk, yk, _) in enumerate(pts):
        if k == i_pos:
            continue
        if abs(xk - xi) <= SAME_L:
            if abs(yk - yi) > t:
                return True
        elif (xk < xi and yi < yk - t) or (xk > xi and yk < yi - t):
            return True
    return False


def _trend_findings(group, out):
    t = math.log(TREND_FACTOR)
    for field, sign in TREND_FIELDS:
        rows = [r for r in group if r[field]]
        if len(rows) < MIN_GROUP:
            continue
        pts = sorted(((math.log(r["L"]), sign * math.log(r[field]), k)
                      for k, r in enumerate(rows)), key=lambda p: (p[0], p[1]))
        core = _consistent_core(pts, t)
        if len(core) == len(rows):
            continue
        majority = 2 * len(core) > len(rows)
        for pos, (_x, _y, k) in enumerate(pts):
            if majority and k in core:
                continue
            if not majority and not _breaks(pts, pos, t):
                continue
            r = rows[k]
            out.append(SeriesFinding(
                SeriesRule.NONMONOTONIC if majority else SeriesRule.INCONSISTENT,
                r["part"], r["name"], field,
                "%s %.4g at L %.4g H runs against the order of its series (%d rows: %s %s "
                "with L) by more than %gx%s" % (
                    field, r[field], r["L"], len(rows), field,
                    "rises" if sign > 0 else "falls", TREND_FACTOR,
                    "" if majority else "; no majority of the series agrees, so "
                    "every row breaking the order is named"),
                r["line"]))


def _convention(ratios):
    """The uH/nH convention a set of L/code ratios agrees on, with its share."""
    c = collections.Counter()
    for q in ratios:
        for name, scale in CONVENTIONS:
            if abs(math.log10(q / scale)) < SNAP:
                c[name] += 1
                break
    if not c:
        return None, 0.0
    name, n = c.most_common(1)[0]
    return name, n / len(ratios)


def _manufacturer_conventions(rows):
    by = collections.defaultdict(list)
    for r in rows:
        if r["code"]:
            by[r["mfr"]].append(r["L"] / r["code"])
    out = {}
    for m, qs in by.items():
        if len(qs) >= CODE_MFR_MIN:
            name, share = _convention(qs)
            if name and share >= CODE_MFR_SHARE:
                out[m] = name
    return out


def _code_findings(group, mconv, out):
    coded = [r for r in group if r["code"]]
    if len(coded) < MIN_GROUP:
        coded_conv = None
    else:
        name, share = _convention([r["L"] / r["code"] for r in coded])
        coded_conv = name if share >= CODE_GROUP_SHARE else None
    conv = coded_conv or (mconv.get(coded[0]["mfr"]) if coded else None)
    if conv:
        scale = dict(CONVENTIONS)[conv]
        for r in coded:
            want = r["code"] * scale
            if abs(math.log10(r["L"] / want)) > math.log10(CODE_FACTOR):
                out.append(SeriesFinding(
                    SeriesRule.VALUE_CODE, r["part"], r["name"], "inductance",
                    "inductance %.4g H is %.3gx its value code %g %s = %.4g H (%s is the "
                    "%s convention)" % (r["L"], r["L"] / want, r["code"], conv, want, conv,
                                        "series'" if coded_conv else "manufacturer's"),
                    r["line"]))


def series_findings(rows):
    """SeriesFindings over row_of() dicts (None entries are skipped)."""
    rows = [r for r in rows if r]
    groups = collections.defaultdict(list)
    for r in rows:
        groups[r["key"]].append(r)
    mconv = _manufacturer_conventions(rows)
    out = []
    for g in groups.values():
        if len(g) < MIN_GROUP:
            if mconv:
                _code_findings(g, mconv, out)
            continue
        _trend_findings(g, out)
        _code_findings(g, mconv, out)
    return out


def check_bodies(bodies):
    """SeriesFindings over unwrapped magnetic bodies (what the ingest gate holds)."""
    return series_findings(row_of(b) for b in bodies)


def scan_file(path):
    rows = []
    with open(path, encoding="utf-8") as fh:
        for n, line in enumerate(fh, 1):
            if not line.strip():
                continue
            try:
                body = unwrap(json.loads(line), ["magnetic"])
            except ValueError:
                continue
            if body:
                rows.append(row_of(body, n))
    return series_findings(rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file", type=Path)
    ap.add_argument("--tsv", type=Path, help="write every finding here")
    a = ap.parse_args()
    found = scan_file(a.file)
    by = collections.Counter((f.manufacturer, f.rule) for f in found)
    print("%d SUSPICIOUS finding(s) on %d row(s)" % (len(found), len({f.line for f in found})))
    for (m, rule), n in by.most_common(40):
        print("  %-32s %-26s %d" % (m, rule, n))
    if a.tsv:
        with open(a.tsv, "w", encoding="utf-8") as fh:
            fh.write("line\tmanufacturer\tpart\trule\tfield\twhy\n")
            for f in found:
                fh.write("%s\t%s\t%s\t%s\t%s\t%s\n" % (f.line, f.manufacturer, f.part,
                                                       f.rule, f.field, f.why))
    return 0


if __name__ == "__main__":
    sys.exit(main())
