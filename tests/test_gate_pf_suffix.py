"""Alf 2026-12-29: a row part number P is named by a stored document that prints exactly
P+"PF" or P+"-PF" (TDK lead-free spelling of the same part), and by nothing looser."""
import sys, tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import ingest_gate as g  # noqa: E402

URL = "https://product.tdk.com/system/files/dam/doc/product/inductor/inductor/smd/catalog/inductor_commercial_power_slf7032_en.pdf"
TEXT = ("Part No.\n SLF7032T-3R3M1R9-2PF  3.3 1.9\n SLF7032T-4R7M1R6-2-PF 4.7 1.6\n"
        " SLF7032T-100M1R1-2PFX 10 1.1\n SLF7032T-150MR90-2HF 15 0.9\n")


def _kind(pn, mfr="TDK"):
    with tempfile.TemporaryDirectory() as d:
        store = g.DocEvidenceStore(d)
        store.register(URL, TEXT, "2026-12-22", "test")
        prev = g.set_evidence_store(store)
        try:
            return g.classify_citation(URL, pn, None, mfr)
        finally:
            g.set_evidence_store(prev)


def test_row_without_pf_named_by_pf_spelling():
    assert _kind("SLF7032T-3R3M1R9-2") == "DOCUMENT_NAMES_PART"


def test_row_without_pf_named_by_dash_pf_spelling():
    assert _kind("SLF7032T-4R7M1R6-2") == "DOCUMENT_NAMES_PART"


def test_pf_row_itself_still_named():
    assert _kind("SLF7032T-3R3M1R9-2PF") == "DOCUMENT_NAMES_PART"


def test_nothing_after_pf():
    # the sheet prints ...-2PFX: neither P nor P+PF is named
    assert _kind("SLF7032T-100M1R1-2") != "DOCUMENT_NAMES_PART"


def test_other_suffix_does_not_count():
    assert _kind("SLF7032T-150MR90-2") != "DOCUMENT_NAMES_PART"


def test_shorter_stem_not_named():
    # P must be the whole stem: SLF7032T-3R3M1R9 is not named by ...-2PF
    assert _kind("SLF7032T-3R3M1R9") != "DOCUMENT_NAMES_PART"


def test_pf_rule_is_tdk_only():
    # Alf's ruling covers TDK's lead-free code, not a general suffix rule for other makers
    assert _kind("SLF7032T-3R3M1R9-2", mfr="Some Other Maker") != "DOCUMENT_NAMES_PART"
    assert _kind("SLF7032T-3R3M1R9-2", mfr=None) != "DOCUMENT_NAMES_PART"
