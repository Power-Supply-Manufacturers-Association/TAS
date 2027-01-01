"""Alf 2027-01-01 (Q125): a stored sheet names part P when it prints P minus a trailing
packaging suffix, but ONLY where the same sheet defines that suffix as packaging. The
match is its own citation kind (DOCUMENT_NAMES_BASE_PACKAGING), not DOCUMENT_NAMES_PART."""
import sys, tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import ingest_gate as g  # noqa: E402

URL = "https://example-maker.test/Magnetics/power/ASPI-0630HI.pdf"
SPEC = ("Electrical Specifications\n"
        "       ASPI-0630HI-1R0M         1.0            9.3           10.0\n"
        "       ASPI-0630HI-2R2M         2.2        18.3              20.0\n")
LEGEND = ("Part Number Identification\n"
          "   Inductance Code        Tolerance        Packaging\n"
          "                                           T15: Tape and Reel\n"
          "   Please refer to the    M: +-20%\n")
# T15 is printed next to the word Packaging, but nothing DEFINES it as packaging
NO_DEFINITION = ("Part Number Identification\n"
                 "   Inductance Code        Tolerance        Packaging\n"
                 "   T15                    M: +-20%\n"
                 "   T15: 15 pcs minimum order\n")


def _kind(pn, text, url=URL):
    with tempfile.TemporaryDirectory() as d:
        store = g.DocEvidenceStore(d)
        if text is not None:
            store.register(url, text, "2026-12-30", "test")
        prev = g.set_evidence_store(store)
        try:
            return g.classify_citation(url, pn, None, "Abracon")
        finally:
            g.set_evidence_store(prev)


def _refused(pn, text):
    body = {"manufacturerInfo": {"name": "Abracon", "reference": pn, "datasheetInfo": {
        "provenance": [{"source": "manufacturerDatasheet", "sourceUrl": URL,
                        "verification": "digitizedFromGraph"}]}}}
    with tempfile.TemporaryDirectory() as d:
        store = g.DocEvidenceStore(d)
        if text is not None:
            store.register(URL, text, "2026-12-30", "test")
        prev = g.set_evidence_store(store)
        try:
            return g.check_citation(body)
        finally:
            g.set_evidence_store(prev)


def test_defined_packaging_suffix_names_part():
    assert _kind("ASPI-0630HI-1R0M-T15", SPEC + LEGEND) == g.DOCUMENT_NAMES_BASE_PACKAGING
    assert g.DOCUMENT_NAMES_BASE_PACKAGING in g.ACCEPTABLE_CITATIONS
    assert g.DOCUMENT_NAMES_BASE_PACKAGING in g.NAMES_PART_CITATIONS
    assert g.DOCUMENT_NAMES_BASE_PACKAGING != "DOCUMENT_NAMES_PART"


def test_defined_packaging_suffix_passes_rule_2():
    assert g.identity_of({"manufacturerInfo": {"reference": "ASPI-0630HI-1R0M-T15"}}) \
        == "ASPI-0630HI-1R0M-T15"
    assert _refused("ASPI-0630HI-1R0M-T15", SPEC + LEGEND) == []
    assert _refused("ASPI-0630HI-1R0M-T15", SPEC + NO_DEFINITION) != []


def test_full_name_match_keeps_its_own_kind():
    assert _kind("ASPI-0630HI-1R0M", SPEC + LEGEND) == "DOCUMENT_NAMES_PART"


def test_suffix_not_in_packaging_context():
    assert _kind("ASPI-0630HI-1R0M-T15", SPEC + NO_DEFINITION) != g.DOCUMENT_NAMES_BASE_PACKAGING


def test_suffix_defined_but_as_something_else():
    # M is defined ("M: +-20%") but as a tolerance, not packaging
    assert _kind("ASPI-0630HI-1R0-M", "ASPI-0630HI-1R0 1.0\n" + LEGEND) \
        != g.DOCUMENT_NAMES_BASE_PACKAGING


def test_base_not_printed():
    # 4R7M is not in the spec table
    assert _kind("ASPI-0630HI-4R7M-T15", SPEC + LEGEND) != g.DOCUMENT_NAMES_BASE_PACKAGING


def test_suffix_removed_from_middle_does_not_count():
    # the sheet prints ASPI-0630HI-1R0M; a row with T15 in the MIDDLE is not that part
    assert _kind("ASPI-0630HI-T15-1R0M", SPEC + LEGEND) != g.DOCUMENT_NAMES_BASE_PACKAGING
    assert _kind("ASPI-0630HI-1R0M-T15X", SPEC + LEGEND) != g.DOCUMENT_NAMES_BASE_PACKAGING


def test_suffix_needs_a_separator():
    assert _kind("ASPI-0630HI-1R0MT15", SPEC + LEGEND) != g.DOCUMENT_NAMES_BASE_PACKAGING


def test_only_the_packaging_suffix_is_stripped():
    # stripping T15 leaves ASPI-0630HI-1R0M-X, which is not printed
    assert _kind("ASPI-0630HI-1R0M-X-T15", SPEC + LEGEND) != g.DOCUMENT_NAMES_BASE_PACKAGING


def test_no_evidence_text():
    assert _kind("ASPI-0630HI-1R0M-T15", None) != g.DOCUMENT_NAMES_BASE_PACKAGING
    assert _refused("ASPI-0630HI-1R0M-T15", None) != []


def test_search_url_never_qualifies():
    url = "https://example-maker.test/search?q=ASPI-0630HI-1R0M"
    assert _kind("ASPI-0630HI-1R0M-T15", SPEC + LEGEND, url=url) \
        != g.DOCUMENT_NAMES_BASE_PACKAGING


def test_definition_matcher():
    assert g.text_defines_packaging_suffix("T2: Tape and Reel (2kpcs / reel)", "T2")
    assert g.text_defines_packaging_suffix("   T15: 1,500pcs / reel", "T15")
    assert g.text_defines_packaging_suffix("-TR = tape & reel", "TR")
    assert not g.text_defines_packaging_suffix("T2: SMD package", "T2")
    assert not g.text_defines_packaging_suffix("T25: Tape and Reel", "T2")
    assert not g.text_defines_packaging_suffix("XT2: Tape and Reel", "T2")
    assert not g.text_defines_packaging_suffix("T2:\nTape and Reel", "T2")
    assert not g.text_defines_packaging_suffix(
        "T2: " + "x" * 41 + " reel", "T2")
