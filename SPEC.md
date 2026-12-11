# Brewery Controller – Rewrite Specification

Working spec for rewriting the brewery controller from Node-RED to a C backend with a new GUI.
The existing Node-RED implementation will be kept under `legacy/node-red/` and must remain runnable;
only one of the two systems may be in control of the outputs at a time.

Status: **draft – requirements gathering, no code yet.**

---

## 0. Functional overview

The controller is the central system for the brewery. It provides:

1. **Manual (local) control** of every device connected to the brewery.
2. **Monitoring:** live data readouts and graphs, organised around the step of the brewing process
   currently in progress.
3. **Automatic control:** steps through the entire brew process without intervention, driven by the
   recipe of the beer being brewed.
4. **Recipe management:** entry, storage and recall of recipes (the input to automatic control).
5. **Batch logging:** every data parameter sampled during a brew is recorded to a log for that batch.

The same controller is also used to run a **still** (distillation): a heating element plus
temperature inputs. The still and the brewery are separate modes of use of the same hardware.

Details of each are TBD in the sections below.

---

## 0.1 Brewery equipment

3-vessel brewery:

| Vessel / device | Equipment known so far |
|---|---|
| **HLT** (hot liquor tank) | Fill solenoid valve (house water supply); float switch at the top (full); 240 V heating element; HLT mixer (circulates water for even temperature); temperature sensor (assumed); pulse-output flow meter at the outlet (on a PCB pulse input); HLT pump (HLT → MLT) |
| **MLT** (mash/lauter tun) | Malt and brewing salts added here before brewing. Lid sprayers (top inlet) plus a bottom inlet/outlet shared with liquid extraction. MLT pump: recirculation loop bottom → Coriolis meter → RIMS tube → lid sprayers |
| **RIMS tube** | Heating tube in the MLT recirculation loop with a 240 V element |
| **Kettle** | Receives hop additions from the hop adder. Kettle pump: recirculation loop kettle → Coriolis meter #2 → counterflow chiller → back to kettle |
| **Counterflow chiller** | In the kettle recirculation loop; chill water supply switched on by the controller |
| **Hop adder** ("Dennis Hopper") | Loaded with hops before brewing; adds them to the kettle at scheduled times (MQTT device) |

## 0.2 Brew day process

### Before brew day (offline)
1. The recipe is designed outside the controller: grains, hops, yeast, other ingredients.
2. Values from that design are entered into the controller, e.g.:
   - grain weight,
   - hop addition schedule (when each addition goes into the kettle),
   - mash duration and temperature,
   - *(full field list TBD)*.
3. Ingredients are prepared and loaded: malt and brewing salts into the MLT, hops into Dennis Hopper.

### Step 1 – Fill HLT
- Controller opens the HLT fill solenoid valve (house water supply).
- Monitors the HLT float switch; closes the valve when the float switch reports full.

### Step 2 – Heat HLT to strike temperature
- Strike temperature is above the mash temperature, so that mixing the water with room-temperature
  grain in a room-temperature MLT reaches equilibrium at the mash temperature.
- Heat with the 240 V HLT element; the HLT mixer can be run to keep the water at a uniform temperature.

### Step 3 – Dough-in
- Strike water volume = grain weight × grist ratio (typically **1.5 qt/lb**). Units in use are
  imperial (lb, qt, °F).
- Controller runs the HLT pump, measuring volume with the HLT outlet flow meter, until the strike
  volume has been delivered, then stops the pump.
- The plumbing splits the flow: part is sprayed over the grain through the MLT lid sprayers, part
  enters through the MLT bottom (the same path later used to draw liquid out of the MLT).

### Step 4 – Mash
- When the strike volume is in the MLT, the **mash timer starts**.
- The MLT pump is turned on: wort is drawn from the MLT bottom, passes through a Coriolis meter, then
  the RIMS tube (240 V element), and returns over the grain through the lid sprayers.
- **Mash temperature is controlled with the RIMS element**, which allows mash schedules:
  - Typical recipe: two steps –
    1. **Saccharification rest** (starch → sugar conversion),
    2. **Mash out** (temperature raised to denature most enzymes, stopping conversion, and to make
       the wort flow more easily).
  - Some recipes use **multiple steps** or a **continuous temperature ramp**.
  - So the recipe holds a mash schedule: an ordered list of steps, each a hold at a temperature for a
    time or a ramp. *(exact step definition TBD)*
  - **Ramps between steps go as fast as possible**, limited by:
    - a configurable **maximum RIMS power** – too much power boils wort in the RIMS tube, which must
      be avoided and cannot be detected directly;
    - the **RIMS flow interlock** – the element only turns on while MLT recirculation flow is detected.
  - Proposal: also cap RIMS power when the **RIMS outlet temperature (T4) approaches the local boiling
    point** (boiling water temp setting, e.g. 210 °F) – an indirect guard against boiling in the tube.
  - **Each rest's timer starts when its temperature is reached.** The batch summary reports how long
    each ramp took.
  - **RIMS flow safety (decided):** a **separate, independent process** that looks **only at MLT flow**
    forces the RIMS output off whenever flow is below the threshold – **regardless of why** (including
    the pump simply being off) and regardless of mode, automation or manual override.
  - **Clogged-sprayer warning (decided):** a separate warning, raised only when the **MLT pump is on**
    and flow drops (warn only; the safety process above handles the element).
- **Coriolis monitoring during the mash:** the MLT-loop Coriolis meter tracks wort **density** and
  **flow rate**. A **dropping flow rate usually indicates a clogged sprayer**.

### Step 5 – Refill HLT and heat to sparge temperature (in parallel with the mash)
- While the mash runs, the HLT is refilled (same fill logic as step 1) and heated to the **sparge
  temperature**.

### Step 6 – Sparge (after mash and mash out are complete)
- Wort is drawn off the grain bed and transferred to the **kettle**.
- Simultaneously, hot sparge water from the HLT is added over the top of the grain, ideally at the
  **same rate** as the wort leaving, so the MLT level stays constant – until no more sparge water is
  needed.
- **Gravity points tracking:**
  - Target gravity points = target pre-boil volume × target pre-boil gravity (both from the recipe).
  - During sparge, the wort gravity (from Coriolis density) and flow rate are integrated over time to
    give the gravity points collected in the kettle.
  - This compensates for variable mash efficiency.
  - *Definition to confirm: see open questions.*
- **End-of-sparge outcomes:**
  - Target points reached **before** target volume → stop; top up with water to reach target gravity
    and volume.
  - Target volume reached **without** target points → add **malt extract powder** (DME) to make up
    the difference.
  - Alternatively, **keep sparging until target points are reached**, then boil harder to evaporate
    the extra volume.
  - **Decided:** the default is the legacy behaviour (stop at target volume *or* target points, then
    prompt for top-up water / DME). **"Sparge to target points, then boil harder"** is a per-recipe
    option. Points use (SG − 1) × 1000 × gal. With that option the controller can use the live kettle
    volume estimate (points ÷ current gravity) to set boil power so the post-boil volume is reached by
    the end of the boil.

### Step 7 – Heat kettle to boil
- After sparging, the kettle is heated to boiling.
- **Boil detection:** inferred from the kettle temperature – the rate of temperature rise slows
  markedly when the wort reaches boiling.

### Step 8 – Boil
- When boiling is detected, the **boil timer** starts. It times the boil and schedules the
  **hop additions**.
- Typical boil length: **60 or 90 minutes** (recipe value).
- Hops can be added at any point during the boil (hop schedule from the recipe; delivered by Dennis
  Hopper).
- Boil intensity can be increased to evaporate extra volume (see sparge outcomes).
- **New feature – hop additions outside the boil** (not supported by legacy):
  - **First wort hops:** dropped into the kettle at the start of sparge (before the wort arrives).
  - **Post-boil additions (whirlpool / hop stand):** defined by **temperature** (proposed best
    practice, to confirm):
    **Confirmed by the user.**
    1. At flame-out, chill (kettle recirculating) to the **hop stand temperature** – default
       **175 °F** (typical 160–185 °F; isomerisation, i.e. bitterness, becomes slow below ~175 °F, so
       lower keeps more aroma, higher adds some bitterness).
    2. Chill water off; drop the hops; **hold for the stand time** – default **20 min** (typical
       15–30) – with the kettle pump recirculating to whirlpool. The kettle element may hold the
       temperature (PID) if the wort cools too fast.
    3. Resume chilling to pitch temperature.
    - Recipe fields per hop stand addition: temperature and hold time. Optional: estimate the stand's
      IBU contribution (the spreadsheet's Tinseth calculation counts 0-minute hops as 0 IBU).
  - No dry-hop reminders.
  - Dennis drops its 7 slots **in order**, so all additions (first wort, boil, post-boil) share one
    chronological list in the recipe, loaded into Dennis in that order.
- During the boil, the **kettle pump** recirculates wort: kettle → **Coriolis meter #2** →
  **counterflow chiller** → back to the kettle.

### Step 9 – Chill
- At the end of the boil, the **kettle element is turned off** and the **chill water is turned on**.
- Wort keeps recirculating through the counterflow chiller (kettle pump), cooling the kettle.
- The wort temperature is monitored. **Chilling stops** when either:
  - the **target (pitch) temperature** is reached, or
  - the wort is **no longer cooling significantly** – e.g. in summer, when the groundwater is warmer
    than the target pitch temperature.

### Step 10 – Transfer and pitch (end of brew day)
- The chilled wort is transferred to the **fermenter** and yeast is pitched.
- This concludes the brew-day process.

## 0.3 Fermentation (future scope)

- The fermenter is temperature controlled, holding the beer at the right temperature for healthy
  fermentation.
- It is **not currently connected** to the brewery controller (it used to be). The user intends to
  reconnect it in future; that needs another temperature controller to monitor the beer temperature
  and switch cooling or heating as needed.
- The fermenter scale and CO2 scale already publish over MQTT.
- **Decided:** the fermenter will have its **own remote controller** (same PCB design as the brewery
  controller, partly populated) and talk to the brewery controller over **MQTT**. The fermenter
  flows' GPIO use on this controller (BCM 4 = OUT2 kettle) goes away.
- **Kegerator:** already has such a controller, currently **not connected** to the brewery controller.
  New scope: **kegerator view/control** in the new system. *(To be specified after the open questions.)*
- **Design implication:** the new system should leave room for a fermentation phase (fermenter
  temperature control and monitoring, and fermentation data in the batch log) even if it is not
  built in the first version.


## 0.4 Still

Uses the same controller in place of the brewery (shared hardware, so the two are mutually exclusive).

**Equipment**
- Heating: the controller output that normally drives the **RIMS element** is repurposed to heat the
  still boiler.
- Temperature sensors: **boiler** and **still head**.
- Future: condenser chill water temperature sensors (**inlet and outlet**) – not fitted yet.

**Process**
1. **Heat-up:** high power until the boiler temperature approaches the wash's boiling point.
2. **Turn down:** power is reduced to the distillation power level before boiling. Too much power
   causes **"puking"** – liquid wash forced through the lyne arm into the output without being
   distilled. This must be avoided.
3. **Distillation:** run at the distillation power level. The **boiler temperature** is monitored,
   since it indicates the remaining alcohol content of the wash.
4. **End:** when the boiler temperature rises above a prescribed value (typically **200 °F**), the
   element is turned off.

**Per-run settings**
- Heat-up and distillation power levels (and the end temperature) are **chosen for each run**,
  depending on:
  - the **product**;
  - the **run type**: **stripping run** (first run of the wash) or **finishing run** (low wines
    distilled a final time before bottling/barrelling);
  - the **still head** fitted: **pot** or **reflux**.
- **Scope decided (for now):** still automation is limited to
  1. **automatic turn-down** from heat-up power to distillation power as the boiler approaches boiling
     (turn-down temperature entered per run), and
  2. **automatic shut-off** when the boiler reaches the end temperature.
  No presets, head-temperature alarms or other still automation yet (future).

## 0.5 GUI

Current pages (layouts are **not** to be copied – the new layout is open to redesign):

| Page | Contents |
|---|---|
| **Brew day** | Everything needed on one page: output controls, numerical input readouts, graphs, current timer and brew stage |
| **Recipe entry** | Enter / recall recipes |
| **Distillery** | Still control |
| **Fermenter monitoring** | Fermentation data (fermenter control is future scope) |
| **Saved batches** | View logged batches |
| **Mobile view** | Separate page for phones – **to be replaced** by a responsive design (see below) |
| **Inventory management** | Ingredient inventory. Rarely used so far; **kept** in the new system, redesigned to be more usable |

Requirement carried forward: during a brew, all controls, readouts, graphs, timers and the current
stage must be available **at a glance on one screen**, without navigating between pages.

Requirement: the new GUI must be **responsive** – the same pages work on a phone and a large screen,
with no separate mobile page.

**Remote access:** the user regularly views **and controls** the system from outside the home network
over **Tailscale**. The GUI must work well over that link (phone on mobile data); no public internet
exposure is needed.

## 0.6 Recipes and recipe design

- Today, recipes are designed in the user's **own spreadsheet** (Google Sheets, on Google Drive),
  developed over years; one spreadsheet per recipe (to confirm). Values are then **entered again by
  hand** into the controller.
- Goal: **combine recipe design with the controller** so data is entered once. Either build recipe
  design into the new system, or integrate with the existing tool (import/sync) – TBD.
- Ties in with inventory: recipes could draw ingredients from inventory (and deduct them when brewed).

### Inventory integration (decided)
- Brewing a batch **deducts its ingredients from stock**.
- At recipe/batch entry, each ingredient is either **picked from items in stock** or **entered as a new
  purchase**: e.g. "bought a 55 lb sack of Pilsner malt, using 25 lb" adds 55 lb to inventory and
  allocates 25 lb, leaving 30 lb in stock.
- **Deduction happens when the batch starts** (not when a recipe is saved – recipes are reusable).
  Proposed: a stock check warns if a batch needs more than is on hand.

### Decisions

- **Recipes and batches are separate.** A *recipe* is reusable. A *batch* is one brew of a recipe:
  it starts as a copy of the recipe (which can be tweaked for that brew) and collects its own
  measurements, sensor log, notes and fermentation log. This replaces the spreadsheet's
  "new tab per brew".
- **No migration** of existing spreadsheet recipes. Recipes are entered in the new system as they are
  brewed.

### Current recipe spreadsheet (reviewed: "Caribou Slobber", latest tab "Nov 2026")

Structure: **one spreadsheet per recipe, one tab per brew** (newest first, back to 2013). Each tab is
both the recipe *and* the batch record (measurements, notes, fermentation checks). The format has
evolved over time; the newest tab is the reference.

**Inputs (per brew)**

| Group | Fields |
|---|---|
| Header | Name, brew date |
| Volumes | Brew (pre-boil) volume, batch (post-boil / into fermenter) volume – gal |
| Efficiency | Estimated brewhouse efficiency (%) |
| Boil | Boil time (min), **boil power (%)** |
| Fermentables | Name, lb, max PPG, °Lovibond (up to 7 rows) |
| Adjuncts | Name, amount, PPG |
| Water adjustments | Est. mash pH; CaSO₄, CaCl₂, MgSO₄, CaCO₃, Ca(OH)₂ for mash and for boil kettle |
| Temps & volumes | Boiling water temp (°F, e.g. 210 – altitude), grain temp, **mash thickness (qt/lb)**, MLT temp, MLT weight (kg), grain absorption (qt/lb) |
| Mash schedule | Step name, temp (°F), time (min) – e.g. Sacch rest 154/60, Mash out 170/10 |
| Hops | Name, oz, AA %, boil time (min, **minutes remaining**: 60 = start of boil, 0 = flameout) |
| Yeast | Strain, attenuation, amount pitched |
| Fermentation schedule | Stage name, temp, duration (e.g. Primary 66 °F 1 week) |
| Notes | Brewing notes, tasting notes |

**Measurements recorded on brew day / during fermentation**

- Gravity/pH table: mid-mash, first runnings, last runnings, pre-boil (before adjustment), into
  fermenter – each with pH, temp (°C), °Brix → SG.
- Pre-boil gravity before/after adjustment.
- Fermenter weights: vessel tare, gross weight before/after pitch, pitch mass/volume, weight after
  fermentation (→ the fermenter scale could supply these).
- Fermentation log: action (e.g. gravity check, cold crash), date, gravity reading, temp.

**Calculations** (all imperial unless noted)

| Output | Formula in spreadsheet |
|---|---|
| Estimated PPG per fermentable | max PPG × estimated efficiency |
| Predicted gravity (pre-boil and batch) | 1 + Σ(lb × est. PPG) / (volume gal × 1000) – i.e. **gravity points = (SG − 1) × 1000 × gal** |
| Batch gravity from measured pre-boil | 1 + (SG_preboil − 1) × V_brew / V_batch |
| Actual brewhouse efficiency | (SG_preboil − 1) × 1000 / (Σ(lb × max PPG) / V_brew) |
| Grist % | lb / total lb |
| Colour (SRM) | Morey: 1.4922 × (Σ(°L × lb) / V_batch)^0.6859 |
| Strike water volume (gal) | total grain lb × mash thickness (qt/lb) / 4 |
| MLT volume required (gal) | grain lb × 10 / 128 + strike volume |
| **Strike water temp** | T_mash + (grain lb × 0.0528 / strike gal)(T_mash − T_grain) + (MLT kg × 0.0505 / strike gal)(T_mash − T_MLT), with T_mash = first mash step temp |
| Sparge volume (gal) | V_brew + absorption (qt/lb) × grain lb / 4 + 0.25 (dead space) − strike volume |
| Total water | strike + sparge |
| Hop utilisation | **Tinseth**: 1.65 × 0.000125^(G_avg − 1) × (1 − e^(−0.04 t)) / 4.15; G_avg interpolated between pre-boil and batch gravity over the boil |
| IBU | oz × AA% × utilisation × 75 / V_batch |
| Predicted FG | 1 + (OG − 1)(1 − attenuation) |
| ABV | 76.08 (OG − FG) / (1.775 − OG) × FG / 0.794 |
| BU:GU | IBU / ((OG − 1) × 1000) |
| Brix → SG | Brix / (258.6 − (Brix / 258.2) × 227.1) + 1 |
| Hydrometer temperature correction | SG + (1.313454 − 0.132674 T + 0.002057793 T² − 0.000002627634 T³) / 1000, T in °F |
| Apparent attenuation / ABV / calories per 12 oz (fermentation log) | standard formulas from OG and current gravity |
| Fermenter volume & density by weight | net weight / (gravity × 1000) → litres; average density = net weight / volume |
| FG from weight loss | (weight after fermentation − tare) / (volume × 1000) |

## 0.7 Manual control and overriding automation

- **Every manual control must be usable at any time, including during an automatic run**, to override
  what automation is doing. Typical reasons:
  - something hasn't gone right – a clogged sprayer, a pump that won't prime;
  - a process AutoBrew doesn't directly support, e.g. a **step mash with multiple rests**.
- Automation must cope with being overridden: it must not silently fight the user (e.g. re-opening a
  valve the user just closed), and it should be possible to hand control back.
- AutoBrew must support **multi-step mash schedules** (legacy supports one rest + mash out only).

**Restart / power loss:** after a reboot during a run, the controller comes back **paused in the same
stage** it was in (heaters off as for any pause), with stage progress and timers preserved, waiting
for the user to resume. Run state must therefore be persisted continuously, not nightly.

**Decided behaviour:**
- **Per-device override:** changing any device by hand during a run puts *that device* in manual.
  Automation stops driving it until the user hands it back; the rest of the sequence (timers, other
  devices) carries on. The GUI shows clearly which devices are overridden.
- **Pause / resume:** a separate control freezes the whole sequence, including its timers, until resumed.
  **All heaters are turned off when pausing**; the user can turn heaters back on manually while paused.
  **On resume, heaters that automation controls are turned back on automatically** (unless the user
  has overridden that heater – see per-device override).
- **Jump to stage:** the user can jump to (or restart / skip) a stage. Used mainly for testing so far,
  but available in live brews too. Before starting the stage, the controller **warns about unmet
  preconditions** (e.g. jumping to sparge with the HLT not full or not at temperature) and asks for
  confirmation.

---

## 0.8 Batch logging

- The legacy batch log works well and is kept in spirit: recipe snapshot plus periodic samples
  (every 10 s) of temperatures, setpoints, heater powers, flows, volumes, densities/gravities, and
  pump/valve states, with the current stage.
- **New: a log ends automatically 2 hours after the chilling stage starts**, if it has not been stopped
  manually (legacy logs can run forever – see the Brown Ale log stuck in `flameOut`). The timeout
  **also cancels AutoBrew** exactly like the Cancel button: all pumps off, valves to their safe
  positions, heaters off, state → idle. The timeout is **paused while kettle-side flow (MMI2) is above
  0.2 gal/min**, so a fermenter transfer in progress is never cut off.
- **New: event log** alongside the samples – stage changes, overrides (device, who/when, released),
  pauses/resumes, jumps, adjustments (top-up water / DME), hop drops, alarms – so the summary and
  graphs can show *why* things happened.
- **Batch summary** – generated from the logged data at the end of a brew, comparing **actuals with
  recipe targets**. Requested by the user:
  - volume and gravity at **start and end of boil**;
  - **average temperature of each mash rest** and of mash out;
  - **strike and sparge water volumes**;
  - **volume transferred to the fermenter**;
  - **final temperature reached** during chilling.

  Also included (agreed):
  - **Efficiency:** mash/brewhouse efficiency from pre-boil gravity points vs. the grain bill's
    potential; predicted vs. actual OG.
  - **Boil-off rate** (gal/h) from the boil start/end volumes.
  - **Losses:** grain absorption (water in − pre-boil volume, per lb), and kettle/chiller dead space
    (post-boil volume − fermenter volume).
  - **Strike accuracy:** strike target vs. actual initial mash temperature – helps tune the strike
    formula (legacy notes report overshoot).
  - **Temperature control quality:** per mash step, time to reach temperature, max overshoot/undershoot,
    time outside ±1 °F.
  - **Recirculation flow:** min/average MLT flow; flagged drops (possible clogged sprayer).
  - **Mash ramps:** time taken to ramp to each step temperature.
  - **Hop additions:** scheduled vs. actual drop-command times (Dennis gives no confirmation).
  - **Chilling:** duration, chiller water in/out temps, cooling rate.
  - **Timeline:** duration of each stage and the whole brew day; pauses, overrides and jumps.
  - **Energy:** kWh per element and total.
  - **Adjustments made:** top-up water / DME added.
  - **Manual measurements:** fields to enter hydrometer/refractometer readings and pH (as in the
    spreadsheet's gravity/pH table) so they appear next to the logged values.
  - **Feedback to brewery settings:** over several batches, suggest updated defaults for efficiency,
    boil-off rate, grain absorption and dead space, so recipe predictions improve.

  Volumes: there is no kettle level sensor. Start-of-boil volume = MMI1 total + top-up water;
  **end-of-boil volume = collected gravity points ÷ end-of-boil gravity** (MMI2), since sugar is
  conserved during the boil. Boil-off rate follows from the two.
- Still runs: **live charts only** (as legacy) – no file log and no summary for now.- **Fermentations are logged separately** from brew-day batches, but each fermentation log is
  **linked to its brew batch** (e.g. by a shared batch identifier, which can also appear in file names).

## 0.9 Kegerator and CO2 scale

**Today**
- The **kegerator** is a converted freezer with its own controller (same family as the brewery
  controller), which controls and monitors its temperature. It runs **Node-RED** at a fixed LAN address
  (`<kegerator-ip>`). Until 2026-12-08 it had no MQTT; it now publishes to the brewery broker
  (see below).
- Integration therefore needs new MQTT messages on the kegerator side (temperature, setpoint, status;
  setpoint command). Options: add them to its Node-RED flows, or run the new backend there too (see
  design items).
- **Legacy kegerator controller (reviewed 2026-12-08, read-only):** NanoPi-class board (host
  `kegerator`, Armbian/Debian 10, kernel 5.4 sunxi), Node.js 14, Node-RED 2.0.6. **No MQTT broker
  installed** (mosquitto inactive; an unused broker config points at localhost). One active tab
  ("Kegerator"); two disabled tabs ("Fermentation Stand", "Main Firmware Flow" – an unrelated
  product template, ignored).
  - **Temperature:** `~/fermStand/getADC` (C++, spawned every 1 s) reads 8 raw counts from the
    ADCs at I²C 0x48/0x49 on `/dev/i2c-0` (PGA ±1.024 V, 64 SPS). Node-RED converts:
    R = counts × FSR / 32767 / 20 µA (**unity gain**), β = 3950, 10 kΩ @ 25 °C, exponential filter
    (coefficient 0.04 from settings). **Only T1 (index 0) is used** for control; T1/T2 are charted.
    Note: the `getADC.cpp` source (Aug 2022) is newer than the binary (Feb 2022), and a manual
    inject can set T1's FSR to 2.048 – so the FSR in use is not certain.
  - **Control:** every 10 s, cooling only, compressor on GPIO **WiringPi 0, active-low** (`gpio
    write 0 0` = on). Start when T > setpoint + deadband and a **15 min minimum off time** has
    elapsed (else status `compressorDelay`); stop when T < setpoint. No maximum run time, no
    sensor-fault check (a shorted thermistor reads hot → compressor runs forever).
  - **Settings** in `~/kegerator/settings.cfg` (JSON, file-watched): `setpoint` (currently 39 °F;
    forced to 40 if missing or < 30), `deadband` (3 °F), `filterCoefficient`, compressor state.
  - **GUI:** current temp, setpoint input, compressor status lamp, 2 h and 24 h charts. No alarms,
    no logging.
  - **MQTT added 2026-12-08** (new nodes only on the Kegerator tab, deployed with "modified nodes"
    so the control loop was not restarted; backups `flows.json.pre-mqtt-20261208`,
    `settings.cfg.pre-mqtt-20261208`). Broker = brewery controller, client id `kegerator`.
    Base topic `<site>/Serve/Kegerator`:

    | Topic | Dir | Payload |
    |---|---|---|
    | `…/Status` | pub, retained, birth/will | `online` / `offline` |
    | `…/AirTemp` | pub, retained, 10 s | `{"currentTemp":41.4,"units":"F","ts":ms}` (T1) |
    | `…/Compressor` | pub, retained, 10 s | `{"status":"idle\|running\|compressorDelay","on":bool,"runningSince":ms\|null,"minOffTime":15,"offTime":ms,"ts":ms}` |
    | `…/Settings` | pub, retained, 10 s | `{"setpoint":39,"deadband":3,"setpointChangeTime":ms,"ts":ms}` |
    | `…/Settings/Set` | sub | `{"setpoint":38}` or `38`; accepted 30–50 °F, else ignored with a warning |

    The 10 s publish doubles as the heartbeat ("not responding for 1 h" = no `AirTemp` for 1 h or
    `Status` = offline). `runningSince` is tracked by the publish node (not persisted; resets if
    Node-RED restarts).
  - **Startup guard added 2026-12-08:** after a reboot `gpio mode 0 out` can leave the active-low
    relay **on** while the status restored from `settings.cfg` says `idle`, and the loop would
    then never switch it off. A startup node (3 s after start) now forces the compressor off and
    starts the 15 min minimum off time.
- A separate **CO2 scale** (ESP32/HX711 smart scale, same design as the fermenter scale) weighs the CO2
  cylinder to detect leaks. It publishes directly to the MQTT broker on the brewery controller:
  `<site2>/kegerator/scale` (plain number, ~1.5 s interval); settings on `<site2>/kegerator/scale/set`
  (`averagingSamples`, `zero`, `calWeight`).
- Legacy CO2 tab: day/week/month weight charts (averaged), and an email if the scale is silent for
  10 min. **There is no working leak (weight-trend) detection** – the user confirms the leak detection
  algorithm was never tested or refined; it is designed fresh in the new system.
- The CO2 scale stays independent of the kegerator controller (no value in routing it through it).

**Requirements (new system)**
- **Graphs:** kegerator temperature and CO2 cylinder weight (day / week / month views).
- **Control:** change the kegerator temperature setpoint from the brewery GUI.
- **Email alarms:**
  - kegerator temperature **out of range** – high: > setpoint + deadband + 3 °F for 10 min; low:
    < setpoint − 3 °F, immediate (see K2);
  - kegerator controller **not responding for 1 hour**;
  - kegerator **compressor running continuously** longer than a setting (default 2 h);
  - CO2 scale **not responding for 1 hour**;
  - proposed: **CO2 leak** – weight falling faster than a set rate (e.g. > X lb/day), and **CO2 low**
    – weight below a set level (cylinder nearly empty).
- Alarms should not repeat endlessly: send once when raised, once when cleared (proposed).
- **Future (leave room for):** per-keg level measurement, possibly per-tap flow, and e-ink
  tap-handle displays (beer name, style, ABV, approximate level), using the `Serve/Kegerator/KegN`
  and `TapN` topics. Requires linking each tap/keg to a batch.

**Leak detection – design notes (proposal)**
- Pouring beer uses CO2 legitimately, but only a few grams per pint, in short steps. A leak is a
  **slow, continuous loss**, including when nobody is pouring (e.g. overnight).
- Proposed method: fit a trend (linear regression) to the averaged weight over a rolling window
  (e.g. 6–12 h), ignoring step changes from pours and cylinder swaps; alarm if the loss rate stays
  above a threshold. Overnight windows give the cleanest signal.
- The reading also shifts in **steps** when the two gas lines off the regulator are moved – another
  reason to ignore step changes and look only at the slow trend.
- Scale drift with temperature can look like a slow loss; the threshold must sit above the drift seen
  in practice. Tune from recorded data before enabling email alarms (start as dashboard-only warning).

---

## 1. Hardware

### 1.1 Host computer

- **NanoPi NEO Air-LTS** (Allwinner H3, Linux), plugged into the custom controller PCB via the
  Raspberry-Pi-style header (board footprint is a 2×20 header; only pins 1–24 are used, which matches
  the NEO Air's 24-pin header).
- The same host runs the **MQTT broker**, and will continue to do so.

### 1.2 Controller PCB (`Brew_controller_1.0.sch` – the board actually installed)

Power: 12 V in (2-pin Phoenix, 10 A fuse, TVS) → 12 V rail for relay coils / outputs; LMR50410 buck → 5 V for
the NanoPi, ADCs, op-amps and thermistor bias. 3.3 V comes from the NanoPi header. Power LED on 5 V.

I²C bus (NanoPi header pin 3 = SDA, pin 5 = SCL, 3.3 V side):

| Address | Device | Notes |
|---|---|---|
| 0x48 | TI TLA2024 4-ch 12-bit ADC | Thermistor channels 1–4 (behind 3.3 V↔5 V level shifter) |
| 0x49 | TI TLA2024 4-ch 12-bit ADC | Thermistor channels 5–8 (behind level shifter) |
| 0x4A | MSP430FR2311 | Pulse counter, on the 3.3 V side of the bus (firmware: see §1.4 Pulse inputs) |

#### Thermistor inputs (8 channels, T1–T8)

- Each channel: LM334 constant-current source (3.3 k set resistor ≈ 20 µA) drives the thermistor to
  ground; ADA4522 op-amp buffers/amplifies; 1 k / 10 nF RC filter into the ADC.
- Schematic notes: thermistor voltage 0.08–1.024 V, unity gain, range −8 °C to 50 °C.
  Also: "For brewery controller, op-amp gains = 10, min temp 42 °F; for fermenter and kegerator,
  gain = 2, min temp −8 °C."
- As drawn, the gain-setting parts are 0 Ω feedback / DNP to ground → **unity gain**. The fitted
  build may differ per channel.

| Channel | ADC | ADC input |
|---|---|---|
| T1 | 0x48 | AIN0 |
| T2 | 0x48 | AIN1 |
| T3 | 0x48 | AIN2 |
| T4 | 0x48 | AIN3 |
| T5 | 0x49 | AIN0 |
| T6 | 0x49 | AIN1 |
| T7 | 0x49 | AIN2 |
| T8 | 0x49 | AIN3 |

#### Digital outputs (5 channels, OUT1–OUT5)

- Each output is driven directly by a NanoPi GPIO into a low-side N-MOSFET (100 k gate pull-down,
  so outputs are off while the GPIO is floating, e.g. during boot). **GPIO high = output on.**
  Each output has an indicator LED driven from the same GPIO.
- The output stage is configured per channel by which parts are fitted (schematic notes):
  - **Relay output** (12 V coil SPDT relay K*n*) – used on the kegerator/fermenter builds.
  - **Active (MOSFET) output** – used on the brewery build.
  - **Direct 3.3 V GPIO output** – only R59 fitted, MOSFET gate jumpered to source.
  - Note on schematic: "For 12 V sourcing output doesn't work. Stupid design flaw."
- Software only needs a GPIO per output; the electrical type per channel is recorded for reference.

| Output | Header pin | Schematic name (RPi BCM) | Likely NanoPi NEO Air line (to verify) | Fitted as |
|---|---|---|---|---|
| OUT1 | 11 | GPIO17 | PA0 | TBD |
| OUT2 | 7 | GPIO4 | PG11 | TBD |
| OUT3 | 19 | GPIO10 | PC0 | TBD |
| OUT4 | 15 | GPIO22 | PA3 | TBD |
| OUT5 | 21 | GPIO9 | PC1 | TBD |

#### Pulse inputs (3 channels, P1–P3)

- 3-pin terminals (GND, signal, 5 V supply for the sensor), TVS protected, 2:1 divider into the
  MSP430FR2311 (P1.0, P1.1, P1.4). Each input has an activity LED.
- The MSP430 counts pulses; the NanoPi polls it over I²C.
- MSP430 also has a 4-pin header (UART RX/TX, RST, TEST) for programming/debug; not connected to the NanoPi.

### 1.3 External devices

| Device | Interface | Provides |
|---|---|---|
| FreeWave multifunction I/O device | Modbus over serial | **TBD** (I/O types and counts) |
| Micro Motion CMF Coriolis meter ×2 (mash 1/4", kettle 1/2") | Modbus RTU over TCP (gateway) | Density, flow, temperature, volume total |
| Automatic hop dropper | MQTT | **TBD** |
| Fermenter scale (ESP32/HX711) | MQTT | Weight, IP, RSSI (JSON `{"weight","ip","rssi"}`); settings topic accepts `averagingSamples`, `zero`, `calWeight` |
| CO2 scale | MQTT | **TBD** |

---

## 1.4 Legacy system – findings from the Node-RED flows (read 2026-12-07)

Source: `~/.node-red/flows.json` (16 tabs), `~/brewery/` on the controller. Host name `<brewery-host>`,
Ubuntu 16.04, Node.js 14, Node-RED 2.2. Node-RED averages **~35 % CPU and ~128 MB RAM** (of 491 MB).
Other services: mosquitto (MQTT broker), tailscaled.

### Thermistor inputs (PCB) – as used
- Read by a C++ helper `~/brewery/getTemps` (spawned every second). It talks to **ADS1115** 16-bit
  ADCs at 0x48/0x49 (the code says ADS1115; schematic says TLA2024), auto-ranges the PGA, and
  converts to resistance assuming **op-amp gain 10** and **20 µA** bias.
- Node-RED converts with the beta equation: **10 kΩ @ 25 °C, β = 3950**, then an exponential filter
  (factor 0.1; 0.3 on T4).

| Ch | Use |
|---|---|
| T1 | MLT temp |
| T2 | HLT temp |
| T3 | RIMS inlet temp |
| T4 | RIMS outlet temp (**RIMS PID input**) |
| T5 | Chiller wort in |
| T6 | Chiller wort out |
| T7 | Chiller water in |
| T8 | Chiller water out (also selectable as still boiler temp) |

### PCB outputs – as used (driven with WiringPi `gpio write <n>` via a spawned process)

| Output | WiringPi pin | Use | Element power |
|---|---|---|---|
| OUT1 | 0 | HLT element | 5.5 kW (legacy docs: 6.5 kW, stale) |
| OUT2 | 7 | Kettle element | 5.5 kW |
| OUT3 | 12 | RIMS element, **or** still heater (switch "RIMS source": brewery/distillery) | – |
| (BCM 4, 27) | – | Fermenter heat / cool (rpi-gpio nodes, fermenter tab – not currently connected) | – |

Heaters use **time-proportioned output with a 1 s cycle** (on for `percent × 10 ms` each second).
**Supply limit (new requirement, 2026-12-08):** heating power budget **11 kW** (240 V / 60 A
breaker): two 5500 W elements may run at full power together, and the average must not stay above
11 kW for more than about a minute. The new system never lets a third element overlap the other
two; when requests exceed the budget it shares by priority RIMS → kettle → HLT (ARCHITECTURE §3.6).
The legacy flows have no such limit.
Each heater has an enable switch, an auto (PID) / manual (%) mode, and a kWh counter.

| Loop | PID input | PID params (pb / ti / td) |
|---|---|---|
| HLT | T2 HLT temp | 2 / 1000 / 20 |
| RIMS | T4 RIMS outlet | 40 / 25 / 15 |
| Kettle | MMI2 (kettle Coriolis) temp | 2 / 6000 / 60 |

### Pulse inputs (MSP430)
- MSP430 at **I²C 0x4A**; read 12 bytes = three 32-bit big-endian pulse counters.
- **Firmware source identified (2026-12-08):** CCS workspace `workspace_v11`, project
  `msp430fr231x_1.c`, file `pulseCounter_v1_0.c` ("As of 6/6/22", last built 2022-06-06 17:09). It is
  the only project that matches the interface: eUSCI_B0 slave at own address **0x4A**, counters on
  **P1.0 / P1.1 / P1.4** (= P1 / P2 / P3 per the schematic), 12-byte big-endian reply. Earlier
  projects are MSP430G2xx experiments or use other addresses / the G2 USCI vectors. (Not verified
  against the flash contents – the debug header is not connected – but nothing else fits.)
- Protocol: a plain **12-byte read** (no register write). The counters are snapshotted when the
  first byte is requested, so the three values are consistent. The byte index only resets after the
  12th byte, so **always read exactly 12 bytes in one transaction** (a shorter read misaligns the
  next one).
- Counting: interrupt per edge on P1.0/P1.1/P1.4, **falling edge** (P1IES set; the comment says
  rising), no debounce, 32-bit counters starting at 0 at MSP power-up. **No reset command** (a
  "Todo" in the source) and **no watchdog**. The host must therefore keep its own offsets (as the
  legacy `accumulatorStart` does), treat a decrease as an MSP reset, and alarm if I²C reads fail.
- Latent firmware issues (harmless today, fix only if it is ever reflashed): the FLL is disabled
  (`SCG0` set, never cleared) after clearing the DCO registers, so the CPU runs on an untrimmed DCO,
  not the intended 16 MHz; if the FLL were enabled at 16 MHz, FRAM wait states (`NWAITS_1`) would be
  required and are not set.
- Pulse input 3 = **HLT outlet flow meter**, K ≈ 2038 pulses/gal. Volume for a step uses an
  accumulator start offset ("reset volume").

### FreeWave I/O (Modbus RTU, `/dev/ttyUSB0`, 57600 8N1, unit 1)

Inputs (polled every second in a chain):

| Register | Type | Use |
|---|---|---|
| 30040 (AI base CH5–8, float32, **high word first**; corrected 2026-12-10 from the "Convert to float" node) | 4–20 mA | CH5 still column take-off temp, CH6 dephlegmator water temp (32–212 °F) |
| 30240 (AI EXP1 CH5–8) | 4–20 mA | CH5 **MLT level** (0.5–19), CH6–8 spare |
| 10404 (DI EXP2 CH5–10) | DI (inverted) | MLT fill valve fully open / fully closed; HERMS (vorlauf) valve fully open / fully closed |
| 10604 (DI EXP3 CH5–10) | DI | CH5 **HLT full float switch** |
| 10804 (DI EXP4) | DI | spare |

Outputs (coils, FC5):

| Coil | Use |
|---|---|
| 2 | Mash (MLT) pump |
| 10 | Enclosure fan (auto: on whenever any heater is on) |
| 200 | Kettle pump |
| 202 | HLT fill valve |
| 203 | Chill water valve |
| 400 / 800 | MLT fill valve **enable / direction** (motorised 5-wire valve) |
| 401 / 801 | Vorlauf (HERMS) valve enable / direction |
| 402 / 403 | Kettle fill valve open / close |
| 600 | HLT pump |
| 601 | HLT mixer |
| 602 | Kettle recirculation valve |
| 603 | Fermenter fill valve |
| 802 | Coriolis meters power (inverted) |

Motorised valves are **throttled by pulsing** open/close for 40–60 ms, and closed fully with
~8–10 s runs; the sparge uses this to control flow. Node-RED leaves the MLT fill valve's enable
coil on while idle; the new system turns it off when no move is in progress (decided 2026-12-11).

### Coriolis meters (Modbus RTU over TCP – serial-to-Ethernet gateway at `<gateway-ip>:8899`)
- **MMI1 = mash meter, unit 2. MMI2 = kettle meter, unit 3.**
- Registers 248–253: density, temperature (°F), flow rate (float32, **low word first** – "word-swapped"); 264: volume total. A coil
  resets the volume total.
- **Slow replies:** measured at bring-up (2026-12-11), reads of 248–253 take 50–420 ms (median ~125–210 ms);
  244 and 264 take ~40 ms. Node-RED's 250 ms timeout drops many of them silently (its getters pass an
  empty message on failure). The new system waits up to 600 ms, and a missed poll only ages the
  reading (stale after `sensor_stale_s`).
- Corrected gravity = density / water density(T), with an **empirical 5th-order polynomial per
  meter** (fitted from tap-water sweeps).

### MQTT
- Broker on the controller. Legacy namespace `<site>/BrewAndDistill/…` (birth/will messages,
  `identify` device discovery, generic `dataPoint`/`value` messages stored as globals).
- Dennis Hopper: `<site>/BrewAndDistill/Kettle/Dennis`, payload `{"add":true}` drops the **next**
  addition (sequential), `{"reset":true}` resets.
- Still: `<site>/distillery/boilerTemp`, `<site>/distillery/headTemp` (digital sensor device).
- Fermenter scale `<site2>/fermenter/scale`, CO2 (kegerator) scale `<site2>/kegerator/scale`,
  iSpindel `ispindel/#`.
- Email alerts (Gmail SMTP): still boiler sensor lost; CO2 scale.

### AutoBrew sequence (as implemented)
Stages: idle → starting (MQTT device check: MMI1, MMI2, Dennis) → hltFill → strikeHeat → doughIn →
mash → mashOutRamp → mashOut → sparge → holdForAdjustment (if needed) → kettleHeat → boil →
flameOut → fermFill → idle/done.

- **Strike temp** = spreadsheet formula, using MLT temp sensor as grain temp and configured MLT weight.
  Waits `strikeHeatDelay` minutes after reaching temperature.
- **Dough-in:** opens MLT fill valve, HLT pump on, stops at strike volume (HLT outlet meter); mixer and
  HLT element off after 8 gal.
- **Mash:** refills HLT. Heat modes `rims` / `herms` / `manual` (config). RIMS: MLT pump on, RIMS
  enabled **5 min after mash start** (avoid overshoot), setpoint = mash temp. Single mash step + mash out
  only (no multi-step yet). HLT heated to mash-out temp + 0.5 for sparge.
- **Mash out:** RIMS setpoint mash-out + 3 °F; waits for MLT temp ≥ mash-out temp, then mash-out time.
- **Sparge (7/13/25 version):** pumps both on; kettle fill valve throttled to hold `spargeRate`
  (gal/min) on MMI1; MLT fill valve throttled so HLT outlet flow/volume tracks MMI1 flow/volume.
  Gravity points integrated each 6 s. Ends when MMI1 volume > pre-boil volume or points > target.
  Then: top-up water = preBoilVol − volume, or DME (lb) = (target SG − kettle SG) × volume / 0.044;
  operator confirms adjustment in a dialog.
- **Kettle heat / boil:** kettle setpoint 190 °F; above 185 °F switch to 75 % fixed; **boil detected
  when MMI2 temp varies < 2 °F over 2 min** (12 samples at 10 s); then boil power from recipe and boil
  timer. Hop additions: each time remaining drops below the next addition time, `{"add":true}` is sent.
- **Chill:** opens chill water; ends when chiller wort-out ≤ pitch temp, or < 0.1 °F change over 1 min.
- **Fermenter fill (optional):** MMI2 volume reset, fermenter fill valve + kettle pump until
  fermenter volume reached or flow < 0.05 gal/min.

### Storage
- Recipes: `~/brewery/recipes/<name>_<yyyymmdd>.recipe` (JSON).
- Batch logs: `~/brewery/batches/<name>_<unix time>` – recipe JSON, then CSV rows **every 10 s** while
  AutoBrew is not idle (≈ 30 columns: temps, setpoints, powers, flows, volumes, densities, pump/valve
  states).
- `brewery.config` (MLT weight, HERMS offset, vessel volumes, max sparge rate, heat mode…),
  `fermenter.config`, `inventory.json`.
- **All global state is saved nightly to `nodered.config` and restored at startup.**

### Recipe fields used by AutoBrew
name, grainWeight, mashTemp, mashThickness, mashTime, mashOutTemp, mashOutTime, spargeRate,
preBoilVol, preBoilGravity, boilTime, boilPower, additions (≤ 7, minutes remaining), pitchTemp,
fermTransfer, fermenterVolume.

### Known problems (from the flow notes and this review)
- **Gravity points use SG × volume** (target = preBoilVol × preBoilGravity; collected += ΔV × SG), so
  the "points" test is dominated by volume. Kettle gravity (points ÷ volume) is still a correct
  average. The new system should use (SG − 1) × 1000 × gal.
- **Chill never ends automatically:** the chill step reads `chillerwortOutTemp`, a stale global from an
  old MQTT sensor (currently null), instead of `chiller.wortOutTemp` (T6). The last batch has been stuck
  in `flameOut` since 2026-11-20, so its log is **still being written every 10 s (39 MB)**, and the
  saved state shows the **chill water valve as open**.
- HLT autofill has **no timeout** – a failed float switch or lost FreeWave comms means the valve stays
  open.
- Heater safety relies on flags in shared global state; RIMS output is shared with the still via a
  switch with two independent control loops.
- Restoring all globals at startup can bring back stale run state.
- The **chill water valve has failed** and needs replacing (hardware, Dec 2026).
- Flow notes list: inaccurate MLT temp probe, density correction doubts, sparge rate oscillation, hop
  additions not firing (additionsToGo), dialogs appearing on two browsers and the run not continuing,
  RIMS not disabled after mash-out, kWh counters wrong, MLT level unstable.

---

## 2. Open questions

Trimmed 2026-12-07: everything answered by the walkthrough or the legacy flows has been folded into
the sections above. Legacy values (thresholds, timings, PID settings) are the defaults unless noted.

### For the user

**Kegerator / CO2 (new)**
- K1. ~~Kegerator controller~~ – reviewed, see §0.9. Follow-ups: K4, K5.
- K4. ~~Kegerator integration~~ – **done**: MQTT added to its Node-RED flows (§0.9).
- K5. ~~Kegerator safety~~ – a failed thermistor is caught by the K2 alarms (shorted → reads hot →
  high alarm; open → reads cold → low alarm). **Compressor run-time alarm: yes** – email when
  `Compressor.runningSince` is older than a setting (default **2 h**; to be tuned from logged
  duty cycles). Raised by the brewery system, not the kegerator.
- K2. ~~Out-of-range temperature~~ – **decided**, relative to the current setpoint and deadband
  (today 39 °F / 3 °F; normal swing ≈ 37.7–42 °F):
  - **High:** T > setpoint + deadband + 3 °F (today > 45 °F) continuously for **10 min** – the delay
    rides through lid openings while loading kegs or working inside.
  - **Low:** T < setpoint − 3 °F (today < 36 °F) – **immediate** (only plausible cause is a
    compressor relay failed closed, or a faulty sensor).
  - Both margins and the delay are settings. Clear when back inside the band (small hysteresis,
    e.g. 0.5 °F). After a setpoint change, suppress both alarms until the temperature first
    reaches the new band (proposed), so a big setpoint change doesn't alarm while it settles.
- K3. ~~CO2 thresholds~~ – **confirmed**: swap-based method. On a new cylinder (large step up in
  weight) record its **full weight**; remaining CO2 ≈ current − (full − fill mass). Fill mass is a
  setting, default **20 lb** (the usual cylinder), overridable per cylinder. Low-CO2 warning margin a
  setting, default 10 % (2 lb on a 20 lb cylinder). Leak threshold to be tuned from data.

**Drive documentation review (2026-12-08)** – sources: "Brewery 2.0 configuration" (IO Assignments
V1/V2, Node-RED variables, MQTT Topic Namespace, Sheet3), "Brewery Controller IO Spreadsheet",
"Fermentation Stand", "Brewery P&ID.png". Code wins unless the user says otherwise.

Resolved in favour of the code (doc is stale, no action):
- FreeWave baud: doc 115200, code **57600**.
- AI base CH5/CH6: doc "Ferm Temp 1/2", code = still take-off / dephlegmator water temps.
- AI base CH7/CH8 (HLT/MLT temps in V1) – superseded by the PCB thermistors.
- "Fermentation Stand" NanoPi sheet (pulse inputs on GPIO, DO1=PG11/DO2=PA0/DO3=PA2) – an earlier
  design; rev 1.0 uses the MSP430 and the code drives WiringPi 0/7/12.
- MLT level scaling: code 4–20 mA → 0.5–19 (inches H2O per doc); Sheet3 has an uncorrected
  calibration (offset ≈ 6.2). Only used *relatively* (hold level during sparge), so the offset does
  not matter; new code keeps a configurable linear scale.
- Gateway serial side (doc): Coriolis meters at **38400 baud**, units 2/3. Not visible in code
  (TCP side only); recorded for reference.

**Rule (user, 2026-12-08): where the code and the documents conflict, the code wins.** The code
has brewed many batches; the documents have not been opened in years.

Answered:
- D1. ~~Thermistor T1/T2~~ – **T1 = MLT, T2 = HLT** (as in the code).
- D2. ~~Element power~~ – elements have been replaced several times; **assume 5500 W for all**
  (HLT included), configurable. The legacy 6.5 kW figure is stale. Docs show each element on two
  SSRs (both legs) from one GPIO.
- D3. ~~E-stop~~ – a wall-mounted E-stop is **hard-wired into the 240 V supply**: it cuts the
  elements and other 240 V loads but **not the controller**. Software does not read it. Implication:
  after an E-stop the controller keeps running and believes heaters are on – the new system should
  detect "heater on but no temperature rise" (see design items) and must not assume output = heat.
- D4. ~~Spare FreeWave outputs~~ – coils 3, 201 and 803 are not switched by the code, so treat
  them as **unused/spare** (user may confirm wiring later).
- D5. ~~Plumbing~~ – the **HERMS coil has been removed**; the **RIMS tube** (direct electric
  heating of the recirculating wort) replaces it. The P&ID is stale on this point. The `herms`
  heat mode is obsolete and is dropped. Coil 401/801 keeps its role as the **vorlauf/recirculation
  valve** (legacy name "HermsValve").
- D6. ~~OUT4/OUT5~~ – **spare**.
- D7. ~~MQTT namespace~~ – **adopt** `<site>/<system>/<device>/<subsystem>[/command]`, JSON
  payloads, systems `BrewAndDistill`, `Ferment`, `Serve`. Future (not in first release, but leave
  room in the namespace and data model): **per-keg level**, possibly **per-tap flow**, and
  **e-ink tap-handle displays** showing beer name, style, ABV and approximate level (fed from the
  batch/recipe data plus keg level).

**Hardware**
1. ~~Element switching / rating~~ – every element is switched by an **SSR**. Ratings unknown; assume
   **5500 W** each, as a configurable per-element setting (legacy 6.5 kW HLT figure is stale – see
   D2). OUT4 (WiringPi 3) and OUT5 (WiringPi 13) are **spare**.
2. ~~MSP430 firmware~~ – found in `workspace_v11` (`msp430fr231x_1.c/pulseCounter_v1_0.c`); see §1.4.
3. ~~Dennis Hopper~~ – **7 slots**, **no drop confirmation** (summary can only report when the drop
   command was sent).
4. ~~Models~~ – FreeWave: wired, stackable I/O modules (base + expansions; exact model TBD, possibly in
   `E:/Brewery/IO-Expansion-User-Manual.pdf`). Coriolis: Micro Motion **CMF series** – MMI1 (mash)
   **1/4"**, MMI2 (kettle) **1/2"**.

**Brewing process**
5. ~~Mash steps~~ – ramps run as fast as allowed; **each rest's timer starts when its temperature is
   reached**; the summary reports each ramp's duration.
6. ~~RIMS dry-fire protection / clogged sprayer~~ – see 0.2 Step 4.
7. ~~End of sparge~~ – legacy behaviour is the default; "sparge to target points, then boil harder" is
   a per-recipe option.
8. ~~Additions outside the boil~~ – first wort and temperature-based post-boil additions; no dry-hop
   reminders. Hop stand procedure confirmed (0.2 Step 8).

**Still**
9. ~~Still automation~~ – only auto turn-down near boiling and auto shut-off at the end temperature, for
   now.
10. ~~Still logging~~ – live charts only, no file log.

**Other**
11. ~~Inventory~~ – deduct at batch start; fields as legacy (hops variety/crop year/alpha/form, grain
    type/°L/quantity) plus **optional** cost, supplier and lot number.
12. ~~Fermenter control~~ – remote controller over MQTT. Kegerator view/control added to scope; spec it
    next.
13. ~~Restart mid-brew~~ – resume paused in the same stage. Log timeout pauses while MMI2 flow
    > 0.2 gal/min.
14. ~~Access control~~ – Tailscale is enough for now; no login.

### Design items (addressed in `ARCHITECTURE.md`, draft 2026-12-08)
- One backend for every controller: the new C backend could run on the kegerator and future fermenter
  controllers as well (same PCB family), configured per site, all talking MQTT – vs. adding MQTT to
  the kegerator's Node-RED flows.
- Safety interlocks and watchdogs: HLT fill timeout / max volume, heater interlocks (flow, liquid
  level, max temperature), sensor-failure and comms-loss behaviour, outputs safe at startup.
  **Defaults decided 2026-12-08:** RIMS min flow 0.5 GPM, RIMS outlet max 200 °F, HLT max 200 °F,
  HLT fill max 10 min, chill water max 90 min without renewal, heating power budget 11 kW (two elements).
  Backups stay on the controller (code on GitHub); inventory starts fresh.
  **Heater-effectiveness check:** the wall E-stop (and a failed element/SSR) removes heat without
  the controller knowing, so warn when a heater has been on hard for a while with no temperature
  rise, and pause the dependent timers rather than counting a rest/boil that is not happening.
- Switching between legacy and new system so both can never drive outputs. **Decided (2026-12-08):**
  whole-system choice – Node-RED (with its dashboard) or the new system (with its GUI), one at a
  time; the Node-RED interface is not supported on the new backend (ARCHITECTURE §9).
- Stage precondition checks for "jump to stage".
- "Temperature has levelled off" detector shared by boil detection and chill stall (legacy defaults:
  < 2 °F over 2 min; < 0.1 °F over 1 min).
- GUI technology and brew-day page contents (which graphs, time spans).
- Data storage for recipes, batches, logs, inventory and configuration.
- Thermistor calibration (offsets/curve fits per channel) and Coriolis water-density curves as
  editable calibration data.

### Notes
- LM334 current is proportional to absolute temperature (≈ +0.34 %/°C), so the thermistor bias current
  drifts with board temperature. Worth keeping in mind when deciding on temperature calibration.
