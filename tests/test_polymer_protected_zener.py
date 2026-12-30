"""EMAS polymerProtectedZener (EMAS polyzen-family 62a0841): a Zener clamp with a series
polymer PTC layer in one package (Littelfuse PolyZen).

Two consumers must know the family:

  * the ingest gate (scripts/ingest_gate.py, rule 5): 22 family-scoped unit bounds, each
    above the largest value the maker prints for the quantity and below 1000x the smallest
    one, so a mV / mA / mOhm / kV slip is refused. electrical.seriesResistance and
    electrical.holdCurrent are paths other protection families use with other magnitudes:
    Field.when scopes each bound to its family, and every other row is judged as before.
  * Blade Runner (tas_validator, check_pz): the thirteen real records carry no finding; a
    mutation of one field fires its rule. Findings are compared by code and severity,
    never by message text. These tests need a module built from this commit: against an
    older build the family is unknown and validate() raises.

The records are the thirteen parts of the family as their product specifications print
them (seven LS, three YC, three YM; page 3 of each), inline: the tests depend on no file
outside the repository and on no sibling schema.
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

FAMILY = "polymerProtectedZener"
_RECORDS = r"""
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V130A16YM", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v130a16ym-product-specification?assetguid=12d42728-b509-4578-812c-fcf566aa871c", "datasheetInfo": {"part": {"partNumber": "ZEN056V130A16YM", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.01, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.11}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 14, "interruptVoltageTestCurrent": 3, "maximumInputVoltage": {"positive": {"voltage": 20, "testCurrent": 3}, "negative": {"voltage": 14, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 3, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 150, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.003, "nominal": 0.0032, "maximum": 0.0034}, "width": {"minimum": 0.0023, "nominal": 0.0025, "maximum": 0.0027}, "height": {"minimum": 0.0011, "nominal": 0.0012, "maximum": 0.0013}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V130A16YM Product Specification, SCD28651 rev C, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v130a16ym-product-specification?assetguid=12d42728-b509-4578-812c-fcf566aa871c", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V130A16YM (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v130a16ym", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V130A24YC", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v130a24yc-product-specification?assetguid=1cd6770e-b485-4c1d-9976-e25fc515b03c", "datasheetInfo": {"part": {"partNumber": "ZEN056V130A24YC", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.11}, "maximumResistanceAfterTrip": 0.17, "interruptVoltage": 24, "interruptVoltageTestCurrent": 3, "maximumInputVoltage": {"positive": {"voltage": 30, "testCurrent": 3}, "negative": {"voltage": 24, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 4, "testVoltage": 24}, "negative": {"current": 40, "testVoltage": 16}}, "peakPulseCurrent": {"current": 160, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 24}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.0048, "nominal": 0.005, "maximum": 0.0052}, "width": {"minimum": 0.0038, "nominal": 0.004, "maximum": 0.0042}, "height": {"minimum": 0.0012, "nominal": 0.0013, "maximum": 0.0014}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V130A24YC Product Specification, SCD28889 rev A, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v130a24yc-product-specification?assetguid=1cd6770e-b485-4c1d-9976-e25fc515b03c", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V130A24YC (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v130a24yc", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V175A12YM", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v175a12ym-product-specification?assetguid=41715262-145c-4350-bfdb-a70d0aab6b46", "datasheetInfo": {"part": {"partNumber": "ZEN056V175A12YM", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 1.75, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.05}, "maximumResistanceAfterTrip": 0.095, "interruptVoltage": 12, "interruptVoltageTestCurrent": 4, "maximumInputVoltage": {"positive": {"voltage": 16, "testCurrent": 3}, "negative": {"voltage": 12, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 3, "testVoltage": 12}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 150, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 12}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.003, "nominal": 0.0032, "maximum": 0.0034}, "width": {"minimum": 0.0023, "nominal": 0.0025, "maximum": 0.0027}, "height": {"minimum": 0.0011, "nominal": 0.0012, "maximum": 0.0013}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V175A12YM Product Specification, SCD28847 rev A, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v175a12ym-product-specification?assetguid=41715262-145c-4350-bfdb-a70d0aab6b46", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V175A12YM (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v175a12ym", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V230A16LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v230a16ls-product-specification?assetguid=1eda81b0-80cb-49a0-9554-6748e1563d16", "datasheetInfo": {"part": {"partNumber": "ZEN056V230A16LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.45, "nominal": 5.6, "maximum": 5.75}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 2.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.06, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "faultCurrent": {"positive": {"current": 5, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 16}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V230A16LS Product Specification, SCD27327 rev F, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v230a16ls-product-specification?assetguid=1eda81b0-80cb-49a0-9554-6748e1563d16", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V230A16LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen056v230a16ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V230A16YC", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v230a16yc-product-specification?assetguid=ccae6052-973b-4929-9aa2-5f35e23e9a33", "datasheetInfo": {"part": {"partNumber": "ZEN056V230A16YC", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 2.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.07, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "maximumInputVoltage": {"positive": {"voltage": 20, "testCurrent": 3}, "negative": {"voltage": 16, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 3, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 150, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.0048, "nominal": 0.005, "maximum": 0.0052}, "width": {"minimum": 0.0038, "nominal": 0.004, "maximum": 0.0042}, "height": {"minimum": 0.0012, "nominal": 0.0013, "maximum": 0.0014}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V230A16YC Product Specification, SCD28843 rev A, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v230a16yc-product-specification?assetguid=ccae6052-973b-4929-9aa2-5f35e23e9a33", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V230A16YC (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v230a16yc", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V260A16YC", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v260a16yc-product-specification?assetguid=9f97bb40-3801-4575-b3e1-91cd383c211f", "datasheetInfo": {"part": {"partNumber": "ZEN056V260A16YC", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 2.6, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.055, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "maximumInputVoltage": {"positive": {"voltage": 20, "testCurrent": 3}, "negative": {"voltage": 16, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 3, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 150, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.0048, "nominal": 0.005, "maximum": 0.0052}, "width": {"minimum": 0.0038, "nominal": 0.004, "maximum": 0.0042}, "height": {"minimum": 0.0012, "nominal": 0.0013, "maximum": 0.0014}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V260A16YC Product Specification, SCD28844 rev A, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v260a16yc-product-specification?assetguid=9f97bb40-3801-4575-b3e1-91cd383c211f", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V260A16YC (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v260a16yc", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN065V130A24LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen065v130a24ls-product-specification?assetguid=734b4946-c180-45ed-ab01-e1b4024e57fa", "datasheetInfo": {"part": {"partNumber": "ZEN065V130A24LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 6.35, "nominal": 6.5, "maximum": 6.65}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 6.3, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.12}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 24, "interruptVoltageTestCurrent": 3, "faultCurrent": {"positive": {"current": 6, "testVoltage": 24}, "negative": {"current": 40, "testVoltage": 16}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 24}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN065V130A24LS Product Specification, SCD27363 rev F, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen065v130a24ls-product-specification?assetguid=734b4946-c180-45ed-ab01-e1b4024e57fa", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN065V130A24LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen065v130a24ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN065V230A16LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen065v230a16ls-product-specification?assetguid=69237bbd-d2fb-464c-8c8d-2c819e4b8956", "datasheetInfo": {"part": {"partNumber": "ZEN065V230A16LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 6.35, "nominal": 6.5, "maximum": 6.65}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 6.3, "holdCurrent": 2.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.06, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "faultCurrent": {"positive": {"current": 3.5, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 16}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN065V230A16LS Product Specification, SCD27315 rev E, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen065v230a16ls-product-specification?assetguid=69237bbd-d2fb-464c-8c8d-2c819e4b8956", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN065V230A16LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen065v230a16ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN098V130A24LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen098v130a24ls-product-specification?assetguid=2306cd55-b127-422b-81a9-88b74fc3aaba", "datasheetInfo": {"part": {"partNumber": "ZEN098V130A24LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 9.6, "nominal": 9.8, "maximum": 10.0}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 9.5, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.12}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 24, "interruptVoltageTestCurrent": 3, "faultCurrent": {"positive": {"current": 3.5, "testVoltage": 24}, "negative": {"current": 40, "testVoltage": 16}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 24}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN098V130A24LS Product Specification, SCD27645 rev D, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen098v130a24ls-product-specification?assetguid=2306cd55-b127-422b-81a9-88b74fc3aaba", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN098V130A24LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen098v130a24ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN132V075A48LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v075a48ls-product-specification?assetguid=f60645e0-d7e3-42fa-ac17-522c926c6c56", "datasheetInfo": {"part": {"partNumber": "ZEN132V075A48LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 13.2, "nominal": 13.4, "maximum": 13.65}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 13.15, "holdCurrent": 0.75, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.28}, "maximumResistanceAfterTrip": 0.45, "interruptVoltage": 48, "interruptVoltageTestCurrent": 3, "faultCurrent": {"positive": {"current": 2, "testVoltage": 48}, "negative": {"current": 40, "testVoltage": 16}}, "maximumTrippedPowerDissipation": 0.8, "maximumTrippedPowerDissipationVoltage": 48}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN132V075A48LS Product Specification, SCD27364 rev D, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v075a48ls-product-specification?assetguid=f60645e0-d7e3-42fa-ac17-522c926c6c56", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN132V075A48LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen132v075a48ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN132V130A16YM", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v130a16ym-product-specification?assetguid=01f16430-620c-4896-a964-c9d2ca363cc9", "datasheetInfo": {"part": {"partNumber": "ZEN132V130A16YM", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 13.2, "maximum": 13.8}, "zenerTestCurrent": 0.01, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 13.15, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.11}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 14, "interruptVoltageTestCurrent": 3, "maximumInputVoltage": {"positive": {"voltage": 28, "testCurrent": 1}, "negative": {"voltage": 14, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 1, "testVoltage": 20}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 80, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.003, "nominal": 0.0032, "maximum": 0.0034}, "width": {"minimum": 0.0023, "nominal": 0.0025, "maximum": 0.0027}, "height": {"minimum": 0.0011, "nominal": 0.0012, "maximum": 0.0013}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN132V130A16YM Product Specification, SCD28652 rev B, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v130a16ym-product-specification?assetguid=01f16430-620c-4896-a964-c9d2ca363cc9", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN132V130A16YM (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen132v130a16ym", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN132V230A16LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v230a16ls-product-specification?assetguid=82a310fc-eacd-4e67-9a78-626a0851cbe8", "datasheetInfo": {"part": {"partNumber": "ZEN132V230A16LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 13.2, "nominal": 13.4, "maximum": 13.6}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 13.15, "holdCurrent": 2.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.06, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "faultCurrent": {"positive": {"current": 2, "testVoltage": 20}, "negative": {"current": 40, "testVoltage": 12}}, "maximumTrippedPowerDissipation": 0.8, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN132V230A16LS Product Specification, SCD27362 rev D, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v230a16ls-product-specification?assetguid=82a310fc-eacd-4e67-9a78-626a0851cbe8", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN132V230A16LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen132v230a16ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
{"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN164V130A24LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen164v130a24ls-product-specification?assetguid=5aa37ae8-684f-4ee1-af9b-89597275eee5", "datasheetInfo": {"part": {"partNumber": "ZEN164V130A24LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 16.1, "nominal": 16.4, "maximum": 16.6}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 16, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.12}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 24, "interruptVoltageTestCurrent": 3, "faultCurrent": {"positive": {"current": 1.25, "testVoltage": 24}, "negative": {"current": 40, "testVoltage": 16}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 24}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN164V130A24LS Product Specification, SCD27330 rev D, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen164v130a24ls-product-specification?assetguid=5aa37ae8-684f-4ee1-af9b-89597275eee5", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN164V130A24LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen164v130a24ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}}
"""
RECORDS = [json.loads(line) for line in _RECORDS.strip().splitlines()]
CAT = g.CATALOGUES["protection.ndjson"]
PZ_FIELDS = [f for f in CAT.fields if f.key.startswith("pz")]

# key: (path under electrical, bound, batch, positive)
EXPECTED = {
    "pzBreakdownVoltage": (("breakdownVoltage",), 200.0, True, True),
    "pzZenerTestCurrent": (("zenerTestCurrent",), 5.0, False, True),
    "pzLeakageCurrent": (("leakageCurrent",), 0.5, True, True),
    "pzLeakageCurrentVoltage": (("leakageCurrentVoltage",), 200.0, False, True),
    "pzHoldCurrent": (("holdCurrent",), 30.0, True, True),
    "pzRatingTemperature": (("ratingTemperature",), 200.0, False, False),
    "pzSeriesResistance": (("seriesResistance",), 5.0, True, True),
    "pzMaximumResistanceAfterTrip": (("maximumResistanceAfterTrip",), 5.0, True, True),
    "pzInterruptVoltage": (("interruptVoltage",), 500.0, True, True),
    "pzInterruptVoltageTestCurrent": (("interruptVoltageTestCurrent",), 100.0, False, True),
    "pzInputVoltagePositiveVoltage":
        (("maximumInputVoltage", "positive", "voltage"), 500.0, True, True),
    "pzInputVoltageNegativeVoltage":
        (("maximumInputVoltage", "negative", "voltage"), 500.0, True, True),
    "pzInputVoltagePositiveTestCurrent":
        (("maximumInputVoltage", "positive", "testCurrent"), 100.0, False, True),
    "pzInputVoltageNegativeTestCurrent":
        (("maximumInputVoltage", "negative", "testCurrent"), 100.0, False, True),
    "pzFaultCurrentPositiveCurrent": (("faultCurrent", "positive", "current"), 500.0, True, True),
    "pzFaultCurrentNegativeCurrent": (("faultCurrent", "negative", "current"), 500.0, True, True),
    "pzFaultCurrentPositiveTestVoltage":
        (("faultCurrent", "positive", "testVoltage"), 500.0, False, True),
    "pzFaultCurrentNegativeTestVoltage":
        (("faultCurrent", "negative", "testVoltage"), 500.0, False, True),
    "pzPeakPulseCurrent": (("peakPulseCurrent", "current"), 5000.0, True, True),
    "pzEsdVoltageAir": (("esdVoltageAir",), 1e5, True, True),
    "pzMaximumTrippedPowerDissipation": (("maximumTrippedPowerDissipation",), 20.0, True, True),
    "pzMaximumTrippedPowerDissipationVoltage":
        (("maximumTrippedPowerDissipationVoltage",), 500.0, False, True),
}


def body_of(rec):
    return rec["protection"]


def electrical(rec):
    return rec["protection"]["manufacturerInfo"]["datasheetInfo"]["electrical"]


def record(reference):
    for rec in RECORDS:
        if rec["protection"]["manufacturerInfo"]["reference"] == reference:
            return copy.deepcopy(rec)
    raise KeyError(reference)


def printed_numbers(field):
    """Every number the thirteen records print for a gate field (each end of a band)."""
    out = []
    for rec in RECORDS:
        for walked in g.walk(body_of(rec), field.segs):
            out += [v for _label, v in g._rule5_values(walked, field.key)]
    return out


def refusing(body):
    """Keys of the protection fields whose rule-5 bound or sign refuses the body."""
    return [f.key for f in CAT.fields if g.check_units(body, [f])]


def slipped(field, factor):
    """A record that prints the field, with every printed number of it multiplied."""
    for rec in RECORDS:
        if any(True for _ in g.walk(body_of(rec), field.segs)):
            rec = copy.deepcopy(rec)
            node = body_of(rec)
            for seg in field.segs[:-1]:
                node = node[seg]
            leaf = node[field.segs[-1]]
            if isinstance(leaf, dict):
                for end in list(leaf):
                    leaf[end] = leaf[end] * factor
            else:
                node[field.segs[-1]] = leaf * factor
            return body_of(rec)
    raise AssertionError("no record prints %s" % field.key)


# ----------------------------------------------------------------------- the fixtures

def test_the_thirteen_records_are_the_family():
    assert len(RECORDS) == 13
    refs = [r["protection"]["manufacturerInfo"]["reference"] for r in RECORDS]
    assert len(set(refs)) == 13
    for rec in RECORDS:
        part = rec["protection"]["manufacturerInfo"]["datasheetInfo"]["part"]
        assert part["family"] == FAMILY


# ------------------------------------------------------------------------- ingest gate

def test_gate_has_exactly_the_family_bounds():
    got = {f.key: (tuple(f.segs[3:]), f.bound, f.batch, f.positive) for f in PZ_FIELDS}
    assert got == EXPECTED
    for f in PZ_FIELDS:
        assert f.segs[:3] == ["manufacturerInfo", "datasheetInfo", "electrical"]
        assert f.unit is None and not f.dwt and f.signed_when is None


@pytest.mark.parametrize("key", sorted(EXPECTED))
def test_bound_is_above_every_printed_value_and_below_1000x_the_smallest(key):
    field = next(f for f in PZ_FIELDS if f.key == key)
    printed = printed_numbers(field)
    assert printed, "no record prints %s" % key
    assert all(v > 0 for v in printed)
    assert max(printed) < field.bound < 1000 * min(printed)


@pytest.mark.parametrize("key", sorted(EXPECTED))
def test_a_1000x_slip_is_refused_by_its_own_bound_only(key):
    field = next(f for f in PZ_FIELDS if f.key == key)
    assert refusing(slipped(field, 1)) == []
    assert refusing(slipped(field, 1000)) == [key]


def test_the_printed_records_pass_rule_5():
    for rec in RECORDS:
        assert [str(r) for r in g.check_units(body_of(rec), CAT.fields)] == []


def test_rating_temperature_in_kelvin_is_refused_and_negative_celsius_is_not():
    rec = record("ZEN056V130A16YM")
    electrical(rec)["ratingTemperature"] = 293.15
    assert refusing(body_of(rec)) == ["pzRatingTemperature"]
    electrical(rec)["ratingTemperature"] = -40
    assert refusing(body_of(rec)) == []


def test_a_negative_magnitude_is_refused():
    rec = record("ZEN056V130A16YM")
    electrical(rec)["faultCurrent"]["negative"]["current"] = -40
    assert refusing(body_of(rec)) == ["pzFaultCurrentNegativeCurrent"]


def test_only_two_shared_fields_are_scoped_away_from_the_family():
    """Every field that existed before the family applies to the same rows as before:
    only the two paths the family shares at another magnitude carry a predicate, and that
    predicate holds for every other family and for a record without one."""
    scoped = {f.key for f in CAT.fields if f.when is not None and not f.key.startswith("pz")}
    assert scoped == {"holdCurrent", "eclSeriesResistance"}
    for fam in ("fuse", "resettableFuse", "gasDischargeTube", "sparkGap", "surgeProtectiveDevice",
                "thermalCutoff", "esdSuppressor", "electronicCurrentLimiter", "fuseHolder", None):
        part = {} if fam is None else {"family": fam}
        body = {"manufacturerInfo": {"datasheetInfo": {"part": part}}}
        for f in CAT.fields:
            applies = f.when is None or f.when(body)
            assert applies == (not f.key.startswith("pz")), (fam, f.key)
    body = {"manufacturerInfo": {"datasheetInfo": {"part": {"family": FAMILY}}}}
    off = {f.key for f in CAT.fields if f.when is not None and not f.when(body)}
    assert off == {"holdCurrent", "eclSeriesResistance"}


def _other(family, **electrical_block):
    part = {"partNumber": "X-1"}
    if family is not None:
        part["family"] = family
    return {"manufacturerInfo": {"name": "Maker", "reference": "X-1",
                                 "datasheetInfo": {"part": part, "electrical": electrical_block}}}


@pytest.mark.parametrize("family", ["electronicCurrentLimiter", "esdSuppressor", None])
def test_series_resistance_keeps_its_500_ohm_bound_outside_the_family(family):
    assert refusing(_other(family, seriesResistance={"nominal": 280})) == []
    assert refusing(_other(family, seriesResistance={"maximum": 500})) == []
    assert refusing(_other(family, seriesResistance={"nominal": 700})) == ["eclSeriesResistance"]


@pytest.mark.parametrize("family", ["resettableFuse", None])
def test_hold_current_keeps_its_1000_a_bound_outside_the_family(family):
    assert refusing(_other(family, holdCurrent=40)) == []
    assert refusing(_other(family, holdCurrent=1000)) == []
    assert refusing(_other(family, holdCurrent=2000)) == ["holdCurrent"]


def test_the_family_is_judged_by_its_own_bounds_on_the_shared_paths():
    rec = record("ZEN132V075A48LS")   # prints the largest series resistance, 0.28 ohm
    electrical(rec)["seriesResistance"] = {"nominal": 280}
    assert refusing(body_of(rec)) == ["pzSeriesResistance"]
    rec = record("ZEN056V260A16YC")   # prints the largest hold current, 2.6 A
    electrical(rec)["holdCurrent"] = 40
    assert refusing(body_of(rec)) == ["pzHoldCurrent"]
    # the contact ESD bound stays the shared one (30 kV on these parts and on esdSuppressor)
    electrical(rec)["holdCurrent"] = 2.6
    electrical(rec)["esdVoltageContact"] = 30000 * 1000
    assert refusing(body_of(rec)) == ["esdVoltageContact"]


def test_the_batch_admits_the_thirteen_records_and_scopes_the_batch_values():
    gate = g.IngestGate("protection.ndjson", validate=False)
    refusals = []
    for rec in RECORDS:
        refusals += gate.offer(copy.deepcopy(rec))
    refusals += gate.batch_refusals()
    assert [str(r) for r in refusals] == []
    assert gate.accepted == 13
    for rec, values in zip(RECORDS, gate.values):
        el = electrical(rec)
        assert values["holdCurrent"] is None and values["eclSeriesResistance"] is None
        assert values["pzHoldCurrent"] == el["holdCurrent"]
        assert values["pzSeriesResistance"] == el["seriesResistance"]
        assert "pzZenerTestCurrent" not in values      # a test condition: batch=False


# ------------------------------------------------------------------------ Blade Runner

@pytest.fixture(scope="module")
def tv():
    return pytest.importorskip(
        "tas_validator",
        reason=f"build the module first (see TAS/validator/BUILD.md); looked in {BUILD}")


def codes(verdict, tv, severity):
    return sorted({f.code for f in verdict.findings if f.severity == severity})


@pytest.mark.parametrize("rec", RECORDS,
                         ids=[r["protection"]["manufacturerInfo"]["reference"] for r in RECORDS])
def test_blade_runner_has_no_finding_on_a_real_record(tv, rec):
    v = tv.validate(rec)
    assert v.valid
    assert codes(v, tv, tv.Severity.Impossible) == []
    assert [(f.code, str(f.severity)) for f in v.findings] == []


def test_blade_runner_skips_what_an_ls_part_does_not_print(tv):
    ls, ym = tv.validate(record("ZEN056V230A16LS")), tv.validate(record("ZEN056V130A16YM"))
    for code in ("PRT_PZ_INPUT_VS_ZENER", "PRT_PZ_ESD_BELOW_LEVEL_1"):
        assert code in ls.skipped and code not in ym.skipped


@pytest.mark.parametrize("key, value, code, severity", [
    # millivolts for volts, milliamperes for amperes, milliohms for ohms, kelvin, kV as V
    ("breakdownVoltage", {"minimum": 5350, "maximum": 5850}, "PRT_PZ_ZENER_RANGE", "Suspicious"),
    ("holdCurrent", 1300, "PRT_PZ_HOLD_RANGE", "Suspicious"),
    ("seriesResistance", {"nominal": 110}, "PRT_PZ_RESISTANCE_RANGE", "Suspicious"),
    ("ratingTemperature", 293.15, "PRT_PZ_RATING_TEMPERATURE", "Suspicious"),
    ("esdVoltageContact", 30, "PRT_PZ_ESD_BELOW_LEVEL_1", "Suspicious"),
    # orderings a real part cannot violate
    ("breakdownVoltage", {"minimum": 5.85, "maximum": 5.35}, "PRT_PZ_BAND_ORDER", "Impossible"),
    ("maximumResistanceAfterTrip", 0.10, "PRT_PZ_RES_ORDER", "Impossible"),
    ("interruptVoltageTestCurrent", 1.3, "PRT_PZ_INTERRUPT_CURRENT_VS_HOLD", "Impossible"),
    ("zenerTestCurrent", 0, "PRT_PZ_POSITIVITY", "Impossible"),
])
def test_blade_runner_fires_the_rule_of_the_mutated_field(tv, key, value, code, severity):
    rec = record("ZEN056V130A16YM")
    assert tv.validate(rec).findings == []
    electrical(rec)[key] = value
    v = tv.validate(rec)
    assert code in codes(v, tv, getattr(tv.Severity, severity))
    assert v.valid == (codes(v, tv, tv.Severity.Impossible) == [])


def test_blade_runner_refuses_a_record_without_a_required_rating(tv):
    for key in ("breakdownVoltage", "holdCurrent"):
        rec = record("ZEN056V130A16YM")
        del electrical(rec)[key]
        with pytest.raises(RuntimeError):
            tv.validate(rec)
    rec = record("ZEN056V130A16YM")
    rec["protection"]["manufacturerInfo"]["datasheetInfo"]["part"]["family"] = "polymerProtectedDiode"
    with pytest.raises(RuntimeError):
        tv.validate(rec)
