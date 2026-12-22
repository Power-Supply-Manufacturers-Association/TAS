# Database metrics (2026-12-22)

**Quality: 78.1 %**  ·  **Coverage: 25.0 %**

Quality = weighted checklist per part, quarantined rows count 0; coverage = distinct live parts / estimated in-scope Datasheet Archive parts. Method: `scripts/db_metrics.py` docstring and `validator/metrics/`; field and curve lists: `scripts/metrics_spec.json`.

| Catalogue | Live | Quarantine | Quality | Existence | Traced | Fields | Curves | URL | Valid | Coverage |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| analog_ics | 9,024 | 25 | 76.4 % | 91.8 % | 54.4 % | 72.6 % | — | 95.9 % | 99.8 % | 27.4 % |
| bjts | 6,455 | 156 | 74.8 % | 97.5 % | 66.0 % | 65.0 % | — | 80.6 % | 96.8 % | 11.6 % |
| capacitors | 986,043 | 8,062 | 73.2 % | 98.8 % | 79.8 % | 81.1 % | 13.0 % | 68.1 % | 99.9 % | 18.1 % |
| connector_accessories | 24,483 | 0 | 61.0 % | 64.3 % | 30.9 % | 70.7 % | — | 69.6 % | 98.2 % | 13.9 % |
| connectors | 900,557 | 37,106 | 69.8 % | 93.8 % | 70.0 % | 61.7 % | 0.0 % | 56.1 % | 95.6 % | 45.2 % |
| controllers | 15,722 | 355 | 75.5 % | 90.8 % | 81.8 % | 51.2 % | — | 95.1 % | 92.4 % | 20.4 % |
| diodes | 60,224 | 4,734 | 68.1 % | 87.1 % | 69.0 % | 68.9 % | 1.3 % | 76.9 % | 99.4 % | 7.5 % |
| filters | 780 | 0 | 64.7 % | 100.0 % | 50.9 % | 87.8 % | 0.0 % | 50.0 % | 100.0 % | — |
| igbts | 2,200 | 806 | 38.8 % | 86.4 % | 44.6 % | 43.5 % | 3.1 % | 75.1 % | 100.0 % | 60.6 % |
| leds | 1 | 0 | 85.3 % | 100.0 % | 100.0 % | 50.0 % | — | 100.0 % | 100.0 % | — |
| magnetics | 136,756 | 1,789 | 70.2 % | 92.7 % | 77.6 % | 72.4 % | 17.3 % | 69.9 % | 97.7 % | 18.9 % |
| mosfets | 14,186 | 2,238 | 55.3 % | 99.0 % | 56.1 % | 62.0 % | 5.3 % | 90.2 % | 98.8 % | 9.7 % |
| potentiometers | 4,222 | 0 | 62.6 % | 61.1 % | 58.6 % | 62.3 % | 47.5 % | 60.5 % | 100.0 % | 10.5 % |
| relays | 11,283 | 21 | 75.3 % | 98.9 % | 57.3 % | 61.8 % | — | 96.3 % | 99.1 % | 8.2 % |
| resistors | 1,427,629 | 2,064 | 89.6 % | 98.9 % | 93.0 % | 89.0 % | 78.6 % | 76.0 % | 100.0 % | 40.7 % |
| rf_transistors | 12 | 0 | 70.4 % | 100.0 % | 100.0 % | 81.5 % | 0.0 % | not measured | 100.0 % | — |
| switches | 17,886 | 3 | 79.1 % | 99.6 % | 83.4 % | 51.1 % | 33.1 % | 88.4 % | 99.5 % | 7.6 % |
| thermistors | 3,279 | 0 | 82.1 % | 99.5 % | 99.5 % | 51.9 % | — | 70.3 % | 99.6 % | 46.3 % |
| timing_devices | 33,196 | 5,765 | 58.9 % | 67.0 % | 54.9 % | 77.4 % | — | 56.1 % | 99.7 % | 2.7 % |
| varistors | 6,227 | 2,485 | 46.8 % | 96.1 % | 71.9 % | 63.6 % | 0.0 % | 72.6 % | 100.0 % | 68.4 % |
| **total** | 3,660,165 | 65,609 | **78.1 %** | | | | | | | **25.0 %** |

## Defects behind the valid column

| Catalogue | Schema-invalid | Not a part body | Blade Runner could not evaluate | Most frequent Blade Runner findings |
|---|---:|---:|---:|---|
| analog_ics | 0 | 0 | 0 | ANA_SUPPLY 8, ANA_SLEW_GBW 7, CMP_TPD 6, GEN_PROVENANCE_MISSING 4 |
| bjts | 0 | 0 | 0 | GEN_SPARSE 375, BJT_HFE_RANGE 18, BJT_VCESAT_RANGE 16, BJT_VCBO_VS_VCEO 1 |
| capacitors | 0 | 0 | 0 | CAP_E_SERIES 1,268, CAP_DF_BOUNDS 464, CAP_MAGNITUDE 28, CAP_ENERGY_DENSITY 24 |
| connector_accessories | 0 | 0 | 0 | GEN_CITATION_SEARCH_QUERY 839, ACC_AWG_AREA 52, GEN_FAMILY_MISMATCH 5 |
| connectors | 0 | 0 | 0 | GEN_SPARSE 74,319, GEN_CITATION_SEARCH_QUERY 4,884, CONN_CONTACT_VOLTAGE 396, GEN_FAMILY_MISMATCH 113 |
| controllers | 0 | 0 | 0 | GEN_SPARSE 2,371, GEN_FAMILY_MISMATCH 24, GEN_PROVENANCE_MISSING 9, CTL_REF_RANGE 2 |
| diodes | 0 | 0 | 0 | DIO_VF_RANGE 370, DIO_VF_POWER 237, DIO_TVS_PULSE_PRODUCT 25, DIO_TVS_ORDERING 22 |
| filters | 0 | 0 | 0 |  |
| igbts | 0 | 0 | 0 |  |
| leds | 0 | 0 | 0 |  |
| magnetics | 0 | 0 | 0 | GEN_SPARSE 4,536, MAG_WINDING_DATA_INCOMPLETE 461, MAG_DCR_PER_H 313, MAG_E_SERIES 276 |
| mosfets | 0 | 0 | 0 | GEN_SPARSE 283, MOS_AMB_PD_THERMAL 46, MOS_BODY_DIODE_VF_SIGN 18, MOS_AMB_DERATING_SHAPE 8 |
| potentiometers | 0 | 0 | 0 |  |
| relays | 0 | 0 | 0 | GEN_FAMILY_MISMATCH 175, GEN_SERIES_IS_MANUFACTURER 24, GEN_SPARSE 10, CONTACT_FORM_THROW 3 |
| resistors | 0 | 0 | 0 | RES_E_SERIES 114, GEN_OVERPRECISION 32, RES_R_RANGE 30, GEN_SPARSE 13 |
| rf_transistors | 0 | 0 | 0 |  |
| switches | 0 | 0 | 0 | GEN_SERIES_IS_MANUFACTURER 152, GEN_SPARSE 42, GEN_FAMILY_MISMATCH 2 |
| thermistors | 0 | 0 | 0 | THERM_TOLERANCE 27 |
| timing_devices | 0 | 0 | 0 | TB_OSC_PULL_RANGE 49, TB_OSC_MODE_FREQ 37, TB_OSC_FREQ_TECH 30, TB_OSC_STABILITY 24 |
| varistors | 0 | 0 | 0 | VAR_CLAMP_RATIO 3 |

126 quarantined rows carry no `_quarantineSource` and are not charged to any catalogue.
