# TAS Schema Reference

JSON Schema documentation for the **Topology Agnostic Structure (TAS)** and the
**Circuit Agnostic Structure (CIAS)** it composes.

All schemas use [JSON Schema 2020-12](https://json-schema.org/draft/2020-12/schema).
Cross-repo `$ref`s resolve by absolute `$id` URI (`https://psma.com/<repo>/<file>.json`).

---

## The model in one picture

A converter is built bottom-up, each level referencing the level below **inline or
by URI** — the same indirection at every tier:

```
TAS   the minimal simulatable deck      (stages + wiring + stimulus + analyses)
 │  stage.circuit  →  inline CIAS  | "TAS/data/circuits.ndjson?name=half-bridge"
 ▼
CIAS  a reusable circuit brick          (ports + components + connections)   ·  a SPICE .subckt
 │  component.data →  inline PEAS  | "TAS/data/mosfets.ndjson?partNumber=…"
 ▼
PEAS  a single part                     (magnetic | semiconductor | capacitor | resistor)
```

The SPICE analogy is load-bearing: **CIAS = a `.subckt`** (a definition with a port
list and internal elements — not runnable alone); **TAS = the deck** (subckts
instantiated, wired at their terminals, with stimulus and analyses). A *full product
converter* would add more CIAS bricks (protection, aux, housekeeping) at a converter
level above TAS — out of scope for TAS.

| File | `$id` | Purpose |
|------|-------|---------|
| `TAS.json` | `…/tas/TAS.json` | Root: `inputs`, `topology`, `outputs?`, `simulation?` |
| `inputs.json` | `…/tas/inputs.json` | Design requirements + operating points |
| `topology.json` | `…/tas/topology.json` | The assembly: stages + inter-stage connections |
| `outputs.json` | `…/tas/outputs.json` | Computed metrics + per-operating-point results |
| `utils.json` | `…/tas/utils.json` | `dimensionWithTolerance` (re-exported from PEAS) |
| `CIAS.json` | `…/cias/CIAS.json` | The circuit brick (separate **CIAS** repo) |

---

## TAS.json

Root document, `additionalProperties: false`. **`inputs` and `topology` are required.**

```
TAS
 ├── inputs       (required)  → inputs.json
 ├── topology     (required)  → topology.json
 ├── outputs      (optional)  → outputs.json
 └── simulation   (optional)  → simulator-agnostic analysis setup
```

---

## inputs.json

### designRequirements — `required: [efficiency, inputType, inputVoltage, outputs]`

| Field | Type | Notes |
|-------|------|-------|
| `efficiency` | `number` (0–1) | Target efficiency, fraction |
| `inputType` | `string` | `dc` / `acSinglePhase` / `acThreePhase` |
| `inputVoltage` | `dimensionWithTolerance` | Volts, from the return/GND terminal. AC: RMS, positive. DC: the **sign is the polarity** (same convention as output `voltage` and COAS port voltages) — a negative-input converter states `{minimum:-60, nominal:-48, maximum:-35}`; all stated bounds share one sign, none is 0; ordering is numeric (`minimum` is the most negative end) |
| `lineFrequency` | `dimensionWithTolerance` | Hz (ac input) |
| `switchingFrequency` | `dimensionWithTolerance` | Hz |
| `isolationVoltage` | `number` | Volts; absent = non-isolated |
| `powerFactorMinimum` | `number` | PFC designs |
| `bidirectional` | `boolean` | — |
| `holdUpTimeMinimum` | `number` | s |
| `outputs[]` | array | Per-rail `{name, voltage, regulation, ratio?}`; `regulation` ∈ `voltage \| current \| both \| constantPower \| fixedRatio \| unregulated`; `ratio` (Vout/Vin) required for `fixedRatio`, optional for `unregulated`, forbidden otherwise |

`inputType: "dc"` **forbids** `lineFrequency`, `powerFactorMinimum` and
`holdUpTimeMinimum`; any AC `inputType` (`acSinglePhase`/`acThreePhase`)
**requires** `lineFrequency`. A `dc` `inputVoltage` is either all-positive or all-negative
(never 0, never mixed); an AC `inputVoltage` is positive.

### operatingPoints — `minItems: 1`, each `required: [name, inputVoltage, ambientTemperature, outputs]`

| Field | Type | Notes |
|-------|------|-------|
| `name` | `string` | e.g. "full_load_Vin_min" |
| `inputVoltage` | `number` | Volts at this point, from the return/GND terminal; non-zero; sign = polarity (negative for a negative-input DC converter), same sign as `designRequirements.inputVoltage` (checked by `scripts/validate_topology.py`: `inputVoltageSignMismatch`, or `inputVoltageSpecSignUndefined` when the requirement has no single non-zero sign); positive for AC |
| `ambientTemperature` | `number` | °C |
| `outputs[]` | array | Per-rail `operatingPointOutput`, `required: [name]`: `{name, voltage?, current|power (exactly one, required), loadType?}` — `voltage` overrides the nominal setpoint for this OP; `current` ≥ 0, where exactly 0 means no load on the rail, while `power` is > 0; `loadType` ∈ `resistive \| constantCurrent \| constantPower` (default `resistive`) |

---

## topology.json — the assembly

`{ stages[], interStageConnections[], gateSignalGroups[]? }`, `additionalProperties: false`.

### stage — `oneOf` (closed variants, discriminated by `role`)

| Variant | role | Shape |
|---------|------|-------|
| `powerStage` | `lineFilter`, `rectifier`, `pfc`, `bulkStorage`, `switchingCell`, `inverter`, `outputRectifier`, `outputFilter` | `{name, role, phaseCount?, circuit, inputPort, outputPort \| outputPorts[≥2]}` — one input; exactly one of `outputPort` / `outputPorts`. `outputPorts` (one binding per rail) is allowed **only for role `switchingCell`** (a non-isolated multi-output cell); every other power role is single-output |
| `isolationStage` | `isolation` | `{name, role, phaseCount?, circuit, inputPort, outputPorts[]}` — the isolated multi-output branch point (multi-output secondaries) |
| `virtualControl` | `control` | `{name, role, controlImplementation:"virtual", model?, senses[], drives[]}` — software/behavioural; **no circuit/ports** |
| `physicalControl` | `control` | `{name, role, controlImplementation:"physical", circuit, ports[]}` — real controller brick, wired electrically; **no senses/drives** |

- `circuit` = `oneOf[ inline CIAS document | URI string ]` (the Lego brick).
- `portBinding` = `{port, returnPort?, type}` where `port` names a terminal on the stage's brick and
  `type` ∈ `portType`. Direction is implied by `inputPort` vs `outputPort`. The optional
  `returnPort` names the brick terminal that is the return (reference) of the binding, so the
  binding types a terminal pair: voltage = V(port) − V(returnPort), current returns through
  `returnPort`. Needed for a floating (differential) pair, e.g. a bridge-embedded load. Absent:
  only `port` is typed. `validate_topology.py` is to check it differs from `port` and resolves
  (not implemented yet).
- `portType` = `acLine | pulsatingDc | dcBus | hfAc | dcOutput | control`
  (`control` is for a physical controller's gate-drive / feedback / enable nets).
- `sense` = `oneOf[ componentSense{stage,component,signal} | netSense{net,signal} ]`.
- `drive` = `{stage, component, signal}` (signal ∈ `gate|enable`).

**Cascade type-signatures:** lineFilter acLine→acLine · rectifier acLine→pulsatingDc ·
pfc pulsatingDc→dcBus · bulkStorage/switchingCell dcBus→dcBus · inverter dcBus→hfAc
(owns the resonant tank) · isolation hfAc→hfAc[] (isolated multi-output) ·
outputRectifier hfAc→pulsatingDc · outputFilter pulsatingDc→dcOutput. A switchingCell may
also fan out (dcBus→dcOutput[], non-isolated multi-output) through `outputPorts`.

### gateSignalGroups — optional switch sets

`gateSignalGroup` = `{name, members[≥1, unique], complementOf?}`, closed; `members` are
`switchRef = {stage, component}` (stage-qualified switch). Each group lists switches that are
always commanded on and off together; `complementOf` names the group it complements (on exactly
while that group is off, apart from dead time). Structural only: timing stays in
`simulation.stimulus` (open loop) or a `virtualControl` drive (closed loop). A switch belongs to
at most one group. The cross-field rules (members resolve to switch components; unique
membership; complement symmetric and not self; equal frequency/duty/phase inside a group;
complementary groups at equal frequency with non-overlapping on-intervals) belong to
`validate_topology.py` because a schema cannot compare fields. Each finding carries a fixed `Check` code. A member is a switch when its part is a SAS mosfet, igbt, bjt, jfet or thyristor (inline or by catalogue URI); a member in a brick given by URI gets a note, not a check. Inside a group, drives must be equal in type, signal and every timing field, with pwm `phase` and `deadTime` compared as stated: stated vs absent is a mismatch. A complementary pwm pair needs `phase` stated on both drives (`complementPhaseUnstated` otherwise); its on-intervals `[phase/360, phase/360 + dutyCycle)` must not overlap, a dead band on either edge being allowed. A complementary pwmSchedule pair must be periodStart/periodEnd, at the same breakpoints, with duties summing to 1; periodCenter is refused. A group may complement only one group. When a document has any switch stimulus, every member must be driven (node stimuli do not count). The only numeric tolerance is `PERIOD_FRACTION_TOLERANCE` = 1e-9 of a switching period, which absorbs float rounding of phase = 360·D.

### interStageConnection — `oneOf` (discriminated by `kind`)

| Variant | kind | Shape |
|---------|------|-------|
| `internalNet` | `wire` | `{name, kind, endpoints[≥2]}` joins stage terminals |
| `externalNet` | `externalPort` | `{name, kind, direction, endpoints[≥1]}` — a converter terminal (Vin/Vout/GND) |

Endpoints are **stage-qualified**: `stagePortEndpoint = {stage, port}` — exactly how a
SPICE parent references a subckt instance's nodes. There is **no coupling variant**:
magnetic coupling lives inside a single multi-winding PEAS component, never across bricks.

---

## CIAS.json — the brick (separate repo)

`{ name, ports[], components[], connections[], provenance? }`, `additionalProperties: false`.
`name`/`ports`/`components`/`connections` are required; `provenance` is optional.
Names (port / component / connection) are **local to the brick**.

| Field | Shape |
|-------|-------|
| `name` | brick type name (the lookup key for `?name=…` references) |
| `ports[]` | `{name, description?}` — external terminals (the studs), `minItems: 1` |
| `components[]` | `{name, data: oneOf[ PEAS doc | URI ]}` |
| `connections[]` | `{name, endpoints[≥2]}` — one electrical net |
| `provenance` | *(optional, added 2026-08, ABT #479)* — PEAS `provenance` structure for the brick as a whole; a DERIVED brick (generated from a model rather than transcribed from a schematic, e.g. connector pin-field parasitic bricks) records its origin here |

The `data` URI grammar is `<catalogue>.ndjson?<key>=<value>` with exactly one
`key=value` pair and exactly three legal keys: `partNumber` (a part-library
lookup, e.g. `mosfets.ndjson?partNumber=C3M0032120K`), `name` (a brick-valued
reference, e.g. `circuits.ndjson?name=half-bridge`), and `placeholder` (a
deliberately unresolvable pre-sourcing slot).

`endpoint` = `oneOf[ pinEndpoint{component,pin} | portEndpoint{port} ]`. A net that
includes a `portEndpoint` is **exposed** at that brick terminal. CIAS has no `kind`
discriminator and no coupling edges — a coupled inductor/transformer is one
multi-winding PEAS part whose coupling lives in its own (MAS) model.

Reusable bricks live in **`TAS/data/circuits.ndjson`** and are referenced by
`"TAS/data/circuits.ndjson?name=<brick>"`.

---

## simulation — simulator-agnostic

`{ analyses[], models[], overrides[], stimulus[], initialConditions[] }`. Carries *what* to
analyse and *which* models to bind — never simulator-specific command syntax. Translatable to
SPICE, PLECS, Modelica, etc.

| Field | Shape |
|-------|-------|
| `analyses[]` | `oneOf[ transient{stopTime,maximumTimeStep?,startTime?} \| ac{sweep,startFrequency,stopFrequency,pointsPerInterval} \| dcSweep{sweptComponent,start,stop,step} \| operatingPoint ]` |
| `models[]` | `{name, format, definition}` — `format` ∈ `spice-model \| spice-subcircuit \| modelica \| verilog-a \| plecs \| table` (the tag lets each backend pick what it understands) |
| `overrides[]` | `{stage, component, model?, parameters[]}` — bind a model / override params on one brick component |
| `stimulus[]` | `oneOf[ switchStimulus \| nodeStimulus ]`, told apart by `signal`. **switchStimulus** `{stage, component, signal ∈ gate\|enable, waveform}` — **open-loop** drive; `waveform` = `oneOf[ pwm{frequency,dutyCycle,onLevel,offLevel,reference,phase?,deadTime?} \| constant{value,reference?} \| pwmSchedule{lineFrequency,lineReference,pulsesPerLinePeriod,phase,pulseAlignment,interpolation,schedule,deadTime,onLevel,offLevel,reference} ]`. A pwm drive states its two levels in volts (signed) and the node they are measured from: `reference` = `oneOf[ {kind:ground} \| {kind:node, node} \| {kind:componentPin, component, pin} ]` (`node` follows the `initialConditions` convention, `<stage>.<net>` allowed; `componentPin` names a pin of a component in the stimulus's own stage circuit). Polarity is the order of the levels: active-high when `onLevel > offLevel`, active-low when `onLevel < offLevel` (a P-FET: `onLevel -8, offLevel 0, reference {kind:componentPin, component:Q1, pin:source}`); `onLevel == offLevel` is refused by `validate_topology.py`. All three are required — there is no implied 0/5 V from ground. A `pwmSchedule` drive is a line-synchronous PWM whose duty follows a schedule over the AC line period (open-loop PFC / Vienna, solved over the line period); every field is required. Switching frequency = `pulsesPerLinePeriod` (integer ≥ 1) × `lineFrequency` (Hz), so the drive repeats exactly every line period. Line phase θ (degrees) is 0 at the positive-going zero crossing of the fundamental of the voltage named by `lineReference` = `oneOf[ {kind:lineToLine, port, returnPort} \| {kind:phaseToNeutral, port} ]` (ports are input `externalPort` names; `phaseToNeutral` is a three-phase phase voltage to the source star point). `schedule` = ≥ 2 breakpoints `{linePhase ∈ [0,360), dutyCycle ∈ [0,1]}`, strictly ascending; `interpolation` ∈ `linear` (periodic: the last breakpoint joins the first at +360°). Switching period k starts at θ_k = 360·(k + `phase`/360)/N (`phase` ∈ [0,360), degrees of the switching period, for interleaving); its duty is the schedule at the period's midpoint θ_k + 180/N, placed by `pulseAlignment` ∈ `periodStart \| periodCenter \| periodEnd` (trailing-edge / symmetric triangle / leading-edge). `deadTime` (s, 0 = none) delays every turn-on edge; levels and `reference` as for `pwm`. The complement of a `periodStart` drive is a `periodEnd` drive with duty 1 − d; `periodCenter` has none. Breakpoint order, equal `lineFrequency` across a document's schedules and within `inputs.designRequirements.lineFrequency`, the reference ports and `onLevel ≠ offLevel` are `validate_topology.py` checks. **nodeStimulus** `{stage, signal: voltage, target, waveform: constant{value, reference}}` — holds one net or component pin of the stage's circuit at a constant voltage `value` (V, signed) from `reference` (required here; same `stimulusReference` as `pwm`, `componentPin` within the same stage): an ideal voltage source between target and reference. `target` = `oneOf[ {kind:net, net} \| {kind:componentPin, component, pin} ]`; `net` is a `connections[].name` of that stage's circuit; a `componentPin` may name a pin no connection wires (a test-point pin dropped from the netlist), the source is then the only thing on it. Only `constant` waveforms; it cannot target an inter-stage connection or external port directly (target a net or pin inside a stage instead), cannot impose a current, and drives no switch, so it does not make a document open-loop (`validate_topology.py` checks target and reference resolve). Example, TI's 0.33 V on the PWM input of PMP21112: `{stage: power, signal: voltage, target: {kind: componentPin, component: R13, pin: "2"}, waveform: {type: constant, value: 0.33, reference: {kind: ground}}}`. |
| `stimulus[].operatingPoints` | Optional, on both variants: the `inputs.operatingPoints[].name` values the stimulus applies at. Absent: every point. At most one stimulus per target at any one point (`switchStimulusTwice`, `nodeStimulusTargetTwice`); unknown names are refused; `gateSignalGroups` are checked at each point. A consumer that does not read the field must refuse a document that states it |
| `event{…}` waveform | Fourth `waveform` variant: `{initialState ∈ on\|off, turnOn, turnOff, onLevel, offLevel, reference}`, all required. The circuit decides the edges, so the period is a result (quasi-resonant, critical conduction, constant on-time). Each edge is a `driveEvent` = `oneOf[ timed{after{component, edge}, delay} \| crossing{sense, direction, level, delay, maximumWait} ]`; `sense` = `oneOf[ pinCurrent{component, pin} \| pinVoltage{component, pin, returnPin} ]`. Everything named sits in the stimulus's own stage circuit. `validate_topology.py` checks that components, pins and driven switches resolve and refuses a drive whose two edges are both timed from its own edges (that is a `pwm`). In a gate-signal group, event drives must have the same events, or repeat both edges of another member with delay 0; a complementary pair is proven when each turns on after the other's turnOff, otherwise a note says the overlap is not checked |
| `initialConditions[]` | `{node, voltage}` — nodes that begin **pre-charged** at t=0 instead of solved from a cold DC operating point (SPICE: `.ic` + UIC); `node` may be `<stage>.<net>` for a net internal to one stage. Or `{stage, component, winding?, current}` — the initial current through one winding of a magnetic component (SPICE: inductor `IC=` + UIC), for LC filters that would otherwise ring far beyond any bounded run. Lets converters whose steady state is unreachable from a cold start — resonant tanks with ill-conditioned DC points, or active synchronous rectifiers that can't self-start into 0 V — begin near steady state. |

A TAS may carry **both** a `virtualControl` stage (closed loop) and `simulation.stimulus`
(open loop); a stimulus on a switch takes precedence over a drive for that switch. A node stimulus is not a drive: it may sit in a closed-loop document.

---

## outputs.json

`{ metrics?, operatingPoints[]? }`, both optional, `additionalProperties: false`.

| Field | Shape |
|-------|-------|
| `metrics` | `{volume?, mass?, footprint?}` — per-design figures independent of operating point (m³, kg, m²) |
| `operatingPoints[]` | `operatingPointResult`, `required: [name]`: `{name, origin?, methodUsed?, efficiency?, switchingFrequency?, inputCurrent?, achievedPowerFactor?, achievedHoldUpTime?, outputResults[]?, stageResults[]?}` |
| `origin`, `methodUsed` | Where the results at that point come from (`manufacturer \| measurement \| simulation`, the PEAS `resultOrigin`) and by which method. Optional, but stated together |
| `inputCurrentResult` | `{rms?, peak?, ripplePkPk?}`, A |
| `outputResult` | `required: [name]`: `{name, voltageMean?, voltageRipplePkPk?, currentMean?}` |
| `stageResult` | `required: [stage]`: `{stage, loss \| lossNotComputable, dutyCycle?, controlVariables[≥1]?, componentResults[]?}` — exactly one of `loss` (W) or `lossNotComputable = {reason: "componentLossNotComputable", components[≥1]}` (the stage total cannot be stated because those components have a notComputable mechanism). `dutyCycle` is for a stage with a single duty control; other stages use `controlVariables` |
| `controlVariable` | `oneOf` discriminated by `kind`: `dutyCycle{value (0,1), switches[]}` · `phaseShift{value (degrees), switches[], relativeTo[]}` · `switchingFrequency{value (Hz, >0), switches[]}`; `switches`/`relativeTo` are `topology.json` `switchRef`s `{stage, component}`. Values reached by regulation at this OP, not inputs |
| `componentResult` | `required: [component]`: `{component, loss?, lossBreakdown[]?, temperature?}` — with `lossBreakdown`, `loss` is the sum of the computed entries and is **absent** when any entry is notComputable (schema-enforced) |
| `mechanismLoss` | `oneOf` discriminated by `status`: `computed{mechanism, loss (W)}` · `notComputable{mechanism, reason, fields[]?}` · `notApplicable{mechanism}` (the mechanism does not exist for this device class — not missing data). A mechanism that cannot be computed is stated as notComputable, never as 0. Each mechanism at most once per component (consumer check) |
| `lossMechanism` | `switchConduction \| diodeConduction \| switchingOverlap \| capacitiveTurnOn \| reverseRecovery \| gateDrive \| magneticCore \| magneticWindingDc \| magneticWindingAc \| capacitorEsr \| resistor` |
| `notComputableReason` | `missingData \| missingTestConditions \| outsideDataRange \| modelNotAvailable`; `fields` lists the part-record fields (dotted PEAS paths) behind the refusal |

There is no `waveforms` field — time-domain results are not modelled here, only
scalar per-OP/per-stage/per-component figures (loss, temperature, duty cycle,
current/voltage statistics).

---

## Validation

```bash
pip install pytest jsonschema referencing
pytest tests/                         # schema + data + referential-integrity tests
python3 scripts/validate_topology.py  # cross-reference integrity (examples + brick library)
```

Structural validation (JSON Schema) is complemented by
`scripts/validate_topology.py`, which checks the references JSON Schema cannot express:
that a `portBinding` names a port the brick declares, that every `{stage, …}` reference
resolves, that no brick port is left unwired, and that names are unique. Bricks
referenced by URI are opaque to the integrity pass (reported as a note).

Full `$ref` resolution requires the sibling repos (PEAS, CIAS, MAS, CAS, SAS, RAS,
CTAS, AAS, CONAS, TDAS) checked out alongside TAS in the `PSMA/` layout.
