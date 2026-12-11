# Brewery Controller – Architecture Proposal

Status: **draft for review** (2026-12-08). Companion to `SPEC.md`, which defines *what* the system
does; this document proposes *how* it is built. Section references (§) point into `SPEC.md`.

---

## 1. Goals and constraints

**Goals**
1. Replace the Node-RED controller with a C backend and a new web GUI, with the same or better
   behaviour on brew day (§0.2), plus the new features in §0.5–§0.9.
2. **Safety first:** no single software fault (crash, hang, bug in the sequencer, lost network,
   lost broker) may leave a heater or the chill-water valve running unattended.
3. Keep the legacy Node-RED system runnable, and make it impossible for both to drive outputs.
4. Testable without hot liquid: the whole brew day must run in simulation on a PC.
5. Small and maintainable by one person: few dependencies, plain C, plain files.

**Constraints (measured on the controller, 2026-12-08)**

| Item | Value | Consequence |
|---|---|---|
| Board | NanoPi NEO Air, 4× ARMv7, **491 MB RAM** | Fine for C; keep the GUI rendering in the browser |
| OS | Ubuntu 16.04 (EOL), kernel 4.14, root on overlayfs, 2.8 GB free | Don't change the OS during the rewrite; avoid new system packages where possible |
| Compiler | gcc 5.4 | **C11**, no newer language features |
| Installed libs | runtime only (sqlite3 3.11, libcurl 7.47, OpenSSL 1.0.2); **no dev headers**, no cmake | **Vendor** sources in the repo; plain `make` |
| Watchdog | `/dev/watchdog` present | Use it (§4.3) |
| GPIO | sysfs (`/sys/class/gpio`) available | No WiringPi dependency; no spawning `gpio` per write |
| Broker | mosquitto 1.4.8 (MQTT 3.1.1), anonymous, port 1883 | Keep; devices already use it |
| Other services | nodered, mosquitto, tailscaled, ntp | Tailscale for remote access (§0.5) |

---

## 2. Overview

```
            browser (phone / PC, over LAN or Tailscale)
                         │  HTTP + WebSocket
┌────────────────────────▼─────────────────────────────┐
│ brewd  – control & data                               │
│  sequencer (AutoBrew, still, hop stand) · PID loops   │
│  process calcs · recipes · inventory · batch log      │
│  alarms & email · MQTT client · HTTP/WS API · storage │
└────────────────────────┬─────────────────────────────┘
                         │  Unix socket (requests ↓, values ↑, 1 s heartbeat)
┌────────────────────────▼─────────────────────────────┐
│ brew-iod – hardware owner & safety layer              │
│  sole access to GPIO, I²C, FreeWave, Coriolis         │
│  safety interlocks · output watchdog · HW watchdog    │
└──┬──────────┬──────────────┬──────────────┬──────────┘
   │GPIO      │I²C           │Modbus RTU    │Modbus TCP
 OUT1–5    ADCs, MSP430   FreeWave stack  Coriolis ×2 (gateway)

 MQTT broker (existing) ◄──► brewd ◄──► Dennis, scales, iSpindel, still sensor, kegerator
```

Two daemons, one static web GUI:

- **`brew-iod`** – owns every piece of hardware and enforces the safety rules. It is small, changes
  rarely, and does not know about recipes or stages. Everything above it can crash without leaving
  a heater on.
- **`brewd`** – everything else: control loops, the AutoBrew sequencer, data, GUI API, MQTT devices,
  alarms.
- **GUI** – static HTML/JS served by `brewd`; all rendering in the browser.

Why two processes rather than one: the user asked for the RIMS flow safety to be **independent of
the control logic** (§0.2 step 4). Putting all interlocks in a separate, simple process means a bug
or crash in the much larger `brewd` cannot bypass them. Why not more: every extra process adds
IPC and failure modes; two is the smallest split that achieves the safety goal.

---

## 3. `brew-iod` – I/O and safety daemon

### 3.1 Responsibilities
1. Read all inputs on a fixed schedule and publish a **snapshot** (value + quality + timestamp per
   channel) to `brewd` every second (temperatures every second; see 3.3).
2. Accept **output requests** from `brewd` (heater %, pump/valve on/off, valve pulses) and apply
   them **only if the interlocks allow** (3.4). Report the *actual* output state and any interlock
   that is holding an output off.
3. Run heater **time-proportioning** itself (1 s cycle, 10 ms resolution = 1 % steps), so heater
   timing does not depend on `brewd` scheduling.
4. Watchdogs (4.3).

### 3.2 Hardware drivers (one thread per bus, so a slow bus can't stall the others)

| Bus | Devices | Notes |
|---|---|---|
| GPIO (sysfs) | OUT1–OUT5 | Pin map from config (WiringPi 0/7/12/3/13 → sunxi lines). Written directly, no spawned processes. Outputs set **off before** being switched to output mode. |
| I²C bus 0 | ADS1115 ×2 (0x48, 0x49), MSP430 (0x4A) | Port of `getTemps.cpp` (PGA auto-range, gain 10, 20 µA). MSP430: exactly **12-byte** reads (§1.4); host keeps offsets; a decrease = MSP reset. |
| Serial `/dev/ttyUSB0` 57600 8N1 | FreeWave stack, unit 1 | Same poll chain as legacy (AI 30040/30240, DI 10404/10604/10804, coil read-back), writes FC5. Valve pulse commands (40–60 ms) timed here. |
| TCP gateway :8899 | Coriolis MMI1 (unit 2), MMI2 (unit 3) | Modbus RTU-over-TCP; registers 248–253, 264, status 244; zero/reset coils. Water-density polynomials applied in `brewd`. |

Modbus: a **small built-in RTU master** (`src/iod/modbus.c`: FC1/2/3/4/5, CRC, one blocking
transaction per call over a serial fd or a TCP socket). Decided in phase 1 instead of vendoring
libmodbus: we use five function codes, it avoids an autotools build and the LGPL linking rules,
and the framing is unit-tested.
Thermistor maths (beta equation, calibration offsets) is done in `brew-iod`, so interlocks work on
real temperatures; calibration data comes from config (6.3).

### 3.3 Timing

| Loop | Period | Notes |
|---|---|---|
| Heater PWM | 10 ms tick, 1 s cycle | Same 1 s cycle as legacy |
| Interlock evaluation | 100 ms | And immediately on any new input value |
| Thermistors | 1 s | 8 channels |
| MSP430 counters | 1 s | |
| FreeWave poll chain | ~1 s | Limited by 57600 baud; measured and reported |
| Coriolis | 1 s | Each meter independently |
| Snapshot to `brewd` | 1 s + on change of any digital state | |

### 3.4 Safety interlocks (enforced in `brew-iod`, regardless of what `brewd` asks)

An interlock forces an output **off** and reports why; the output stays off until the
condition clears **and** `brewd` re-requests it (no silent auto-restart of heaters).

| # | Output | Rule (thresholds are settings) |
|---|---|---|
| S1 | RIMS element (OUT3, brewery mode) | **MLT flow ≥ minimum** (MMI1 flow, default **0.5 GPM**) for ≥ 2 s; off instantly when flow drops or MMI1 data is stale. Independent of pump state or stage (§0.2 step 4). |
| S2 | RIMS element | RIMS outlet temp (T4) ≤ max (default **200 °F**) and sensor valid. |
| S3 | Any heater | Its control sensor valid (in range, not stale > 5 s, not open/short). |
| S4 | HLT / kettle element | Vessel temp ≤ max (HLT default **200 °F**; kettle has no upper limit – it boils – but requires a valid MMI2 temp). |
| S5 | Still heater (OUT3, still mode) | Boiler temp valid (MQTT still sensor via `brewd` relay, stale > 30 s → off) and ≤ cut-off (§0.4, 200 °F). |
| S6 | Any heater | **`brewd` heartbeat** received within 5 s (4.3). |
| S7 | HLT fill valve (coil 202) | Closes on HLT full float switch (DI 10604); max open time (default **10 min**). |
| S8 | Chill water valve (coil 203) | Max open time without renewal (default **90 min**) – prevents the "valve left open for days" failure. |
| S9 | Element supply budget | Rated power switched on at any instant ≤ budget (default **11 000 W** = two 5500 W elements; 240 V / 60 A breaker); 60 s rolling average > budget → all heaters off. Power scheduler (3.6). |
| S10 | Mode lock | OUT3 is RIMS **or** still, selected by a mode that can only change while OUT3 is off. |

"Heater on but no temperature rise" (E-stop pressed, element/SSR failed, §2 D3) is a *warning*
raised by `brewd` (5.5), not an interlock – it cannot be detected reliably fast enough to act on.

### 3.5 Interface to `brewd`
Unix domain socket, newline-delimited JSON (simple to debug with `socat`). Messages:
`snapshot` (↑ 1 s), `event` (↑ interlock tripped/cleared, comms lost/restored), `request`
(↓ set output), `heartbeat` (↓ 1 s), `config` (↓ at connect). `brew-iod` also offers a
**read-only** mode (no outputs) for bring-up and a `--sim` mode (8).

### 3.6 Power scheduler (supply budget, S9)
Budget **11 kW** (decided 2026-12-08): any **two** 5500 W elements may run at full power together;
all three may not. The rule from the user is on the *average* – it must not stay above 11 kW for
more than about a minute – but `brew-iod` meets it the strict way, which costs nothing:

- **Per-cycle slicing.** Each heater's requested duty (0–100 %) is a share of the 1 s PWM cycle.
  `brew-iod` places the on-times so that at most 11 kW (two elements) conducts at any instant.
  Since 11 kW = two elements, any set of requests averaging ≤ 11 kW always fits: e.g. RIMS 60 %,
  kettle 80 %, HLT 60 % (= 2 cycles' worth) all run at their full requested power, staggered.
- **Over budget.** If the requests add up to more than two elements' worth (e.g. kettle 100 %,
  HLT 100 %, RIMS 50 %), the cycle is shared by **priority** RIMS → kettle → HLT (still is
  exclusive with RIMS, S10): higher priorities get their full request, lower ones what is left.
  `brewd` is told the *granted* duty for PID anti-windup and the GUI ("HLT limited by power
  budget").
- **Backstop.** Independently of the slicing, `brew-iod` keeps a 60 s rolling average of the
  rated power actually switched on. Above the budget (only possible through a bug) → all heaters
  off and an alarm. The window (60 s) and budget are settings.
- Ratings, budget, window and priority live in `site.json`, so different elements or supply
  just change numbers. The minute of allowed overshoot is deliberately **not** used: it would only
  matter if all three elements needed full power at once, which no brew stage does.

---

## 4. Safety and failure behaviour

### 4.1 Startup
All outputs are driven off first (GPIO low before direction=out; FreeWave coils written 0), then
inputs are read, then `brewd` may take control. A restart **never** resumes heating on its own;
AutoBrew restarts **paused** in the same stage (§0.7), and the user resumes.

### 4.2 Failure table

| Failure | What happens |
|---|---|
| `brewd` crashes or hangs | `brew-iod` sees no heartbeat for 5 s → all heaters off, chill-water valve closed, pumps/valves held; systemd restarts `brewd`, which resumes **paused**. |
| `brew-iod` crashes | systemd restarts it (outputs re-initialised off). If it hangs, the **hardware watchdog** reboots the board → GPIOs float → 100 k pull-downs keep the SSRs off. FreeWave outputs go to their **comm-timeout default (off)** – see 4.4. |
| Whole board hangs / power loss | Same as above: SSRs off by pull-down; FreeWave defaults after its timeout. |
| Sensor fails | Interlock S3 → that heater off; alarm. |
| Coriolis gateway lost | MMI1 stale → RIMS off (S1); MMI2 stale → kettle off; alarm; sequencer pauses if the stage needs it. |
| FreeWave lost | Pumps/valves unknown → sequencer pauses, alarm; FreeWave applies its defaults after the timeout. |
| Broker down | Brewing continues (devices not essential except Dennis: hop additions are flagged as missed and the user is alerted on the GUI). Email still works (direct SMTP). |
| Network / Tailscale down | Brewing continues; GUI unavailable remotely. |
| Wall E-stop pressed | 240 V loads lose power; controller keeps running. `brewd` warns "no heat" (5.5) and pauses step timers. |

### 4.3 Watchdog chain
1. **`brewd` → `brew-iod` heartbeat** (1 s; timeout 5 s → heaters off, chill water closed).
2. **systemd** `Restart=always` for both daemons, plus `WatchdogSec=` (sd_notify) so a hung
   process is killed and restarted.
3. **Hardware watchdog** `/dev/watchdog` petted by `brew-iod` (e.g. 15 s timeout) → board reboot.
4. **FreeWave communication timeout** → outputs to default state (4.4).
5. **Physical:** pull-downs on the MOSFET gates; wall E-stop on the 240 V supply.

### 4.4 FreeWave fail-safe (needs a one-time configuration)
The FreeWave I/O manual (IOE/IOEX-4422) supports a **communication timeout** ("Default Delay",
seconds without a Modbus query) after which each DO goes to its **default state** if "Apply
Default" is set, plus a **Comm Timeout Latch** (register 40129) that reports it happened. Plan:
read the current settings at bring-up; set Apply Default = yes, default = **off** for every used
coil (coil 802 is inverted – default off = Coriolis meters powered, which is what we want),
timeout ≈ 10 s. `brew-iod` reads and clears the latch at start and logs if it was set.
Not changed until the legacy/new switchover tests (Node-RED owns the port today).

---

## 5. `brewd` – control and data daemon

Single-threaded event loop (`poll()` + `timerfd`), with two worker threads for slow work
(storage writes, email). Modules:

### 5.1 Process model and controllers
- Engineering values from `brew-iod` snapshots + MQTT devices → one **process image** (temps,
  flows, volumes, densities, corrected gravity, levels, output states).
- **PID loops** (HLT, RIMS, kettle; still) – port legacy parameters (§1.4 table), with output
  clamps (RIMS max power for ramps, §0.2 step 4), anti-windup, and bumpless auto/manual transfer.
- Derived values: corrected gravity (per-meter density polynomial), gravity points
  `(SG−1)×1000×gal` (§0.2 step 6), volumes from Coriolis totals and HLT pulse meter, energy (kWh)
  per element from actual on-time × configured power (5500 W default).

### 5.2 Sequencer
AutoBrew (§0.2), hop stand, and the still automation (§0.4) are **table-driven state machines**:
each stage declares entry actions, the outputs it controls, a run function, exit conditions, and
**preconditions** (used by jump-to-stage, §0.7). Stages:
`idle → hltFill → strikeHeat → doughIn → mash(steps…) → mashOut → sparge → kettleHeat → boil →
flameOut/hopStand → chill → transfer → done`, plus the independent "HLT refill & heat for sparge"
branch that runs during the mash.

Override model (§0.7): every output has an **owner** – `auto` (sequencer) or `manual` (user).
Taking a device manual doesn't stop the sequencer; Pause turns heaters off and freezes timers;
Resume returns auto-owned heaters to auto. Jump-to-stage checks preconditions and asks for
confirmation listing the failed ones.

Shared helpers: **plateau detector** (slope over a window; boil detection and chill stall,
legacy defaults), **heater-effectiveness check** (5.5), step timers that start on reaching
temperature (§0.2 step 4).

### 5.3 State persistence and resume
The sequencer state (stage, step, timers, targets, owners, batch id) is written atomically
(`write tmp → fsync → rename`) on every change and every 10 s. On start, `brewd` reloads it and
comes up **paused in the same stage** (§0.7).

### 5.4 Batch logging (§0.8)
Starts with AutoBrew; samples every **1 s** (legacy 10 s) to a per-batch CSV; events (stage
changes, overrides, alarms, additions) to the database; auto-ends 2 h after chill starts, paused
while MMI2 flow > 0.2 GPM, and then runs the same shutdown as Cancel. Batch summary computed at
end (§0.8 list).

### 5.5 Alarms and notifications
One alarm engine: each alarm has a condition, delay, hysteresis, severity, and channels (GUI,
email). Raised once and cleared once (no repeats). Covers brewery (sensor faults, interlocks
tripped, comms lost, "heater on but no temperature rise", missed hop addition), still (boiler
sensor lost), kegerator (K2, K5, not responding 1 h), CO2 (low, leak, not responding 1 h).
Email via **SMTP with libcurl** (Gmail app password, as legacy), queued with retry.

### 5.6 MQTT
Client (libmosquitto, vendored) connected to the local broker:
- **Devices in:** Dennis Hopper, fermenter scale, CO2 scale, iSpindel, still temperature sensor,
  kegerator (`<site>/Serve/Kegerator/#`), future fermenter.
- **Commands out:** Dennis `{"add":true}`, kegerator setpoint, scale settings.
- **Mirror out:** key brewery values under `<site>/BrewAndDistill/<device>/<subsystem>` (§2 D7) so
  other tools can watch; read-only (no control over MQTT for brewery outputs, initially).
- Birth/will `…/BrewAndDistill/Status` = online/offline.

### 5.7 API
HTTP REST (JSON) for everything stored (recipes, batches, inventory, config, calibration, alarms)
and actions (start/pause/resume/cancel, jump, override, setpoints); one **WebSocket** pushing the
live process image (1 s), events and alarms. Embedded server: **CivetWeb** (MIT, single C file,
WebSocket support). The GUI uses only this API, so a future app or script can too.

---

## 6. Storage

### 6.1 Layout (`/var/lib/brewery/`, all paths configurable)

| What | Format | Why |
|---|---|---|
| Recipes, batches (metadata, notes, summary), inventory (items, lots, transactions), events, alarms, config history | **SQLite** (`brewery.db`, WAL) | Relational data (recipe ↔ batch ↔ inventory), atomic updates, one file to back up. SQLite amalgamation vendored. |
| Brew-day / still-run time series | **CSV per run** (1 s, ~40 columns, ~2 MB per brew) | Append-only (SD-card friendly), opens directly in a spreadsheet, easy charting of past batches. |
| Long-term histories (kegerator temp, CO2 weight, fermentation) | SQLite table, **1-min averages** | Day/week/month charts (§0.9); ~0.5 M rows/year/channel – small. |
| Live charts | In-memory ring buffer in `brewd` (12 h at 1 s, float32 ≈ 7 MB) | Fast; no disk reads for the brew-day page. |
| Sequencer state | `state.json` (atomic replace) | Resume after restart (5.3). |
| Configuration | `site.json` (+ edits via GUI, versioned in DB) | 6.2 |

Fermentation logs are separate files/rows linked by **batch id** (§0.8).

### 6.2 Configuration as data
A single `site.json` describes the **hardware map** (which physical channel is which role:
`T1 = MLT temp`, `coil 203 = chill water`, `OUT3 = RIMS/still`…), element powers, interlock
thresholds, PID parameters, MQTT site prefix and device topics, email settings, alarm
thresholds. The I/O assignments live in one place in the repo, so docs can't drift from code
again (the problem found in the Drive review). Secrets (SMTP password) in a separate
`secrets.json`, git-ignored.

### 6.3 Calibration
Per-thermistor offset (or 2-point / beta fit), Coriolis water-density polynomials, HLT pulse
meter K-factor, MLT level scale, scale tares – stored in the DB, editable in a Settings page with
a "capture reading" helper, change-logged with date.

### 6.4 Backups
Nightly `sqlite3 .backup` + the CSV folder copied to a dated archive on the controller, keeping
N days (decided: **on the controller only**). Code is recovered from GitHub; `site.json` and
settings are inside the database backup / repo-tracked example.

---

## 7. GUI

- **Technology:** static single-page app, **Preact + htm** (no build step – plain ES modules that
  can be edited in place), **uPlot** for charts (≈ 40 KB, handles 100 k+ points smoothly on a
  phone). All assets served locally (no CDN; works on the LAN without internet). Responsive CSS,
  one layout for phone and PC (§0.5).
- **Pages** (§0.5): Brew day (process view, stage, timers, key graphs, override controls),
  Manual control, Recipes (design + formulas §0.6), Batches (log, summary, notes, charts),
  Inventory, Still, Fermentation, Kegerator & CO2, Alarms & events, Settings & calibration.
- **Access:** no login (§0.5, Tailscale + LAN). `brewd` binds to the LAN and Tailscale interfaces
  only. Destructive actions (cancel batch, jump stage, delete) need a confirmation step.

---

## 8. Simulation and testing

- **`brew-iod --sim`** replaces the drivers with a **plant model**: vessel volumes and heat
  capacities, element power, losses, pump flows, Coriolis density from a gravity model, float
  switch, valves, plus fault injection (sensor open/short, comms loss, element dead, E-stop).
  Time can run **accelerated** (e.g. ×60) so a full brew day runs in minutes.
- Runs on a PC (Linux or WSL) and on the controller.
- **Unit tests:** recipe formulas (strike temp, Tinseth IBU, Morey SRM, ABV – §0.6),
  gravity points, density correction, PID, plateau detector, interlocks.
- **Scenario tests in sim:** full AutoBrew; pause/resume; restart mid-stage; jump with failed
  preconditions; every interlock; every row of the failure table (4.2).
- **Bring-up on hardware:** read-only mode first (compare readings with Node-RED's), then manual
  outputs with water, then an AutoBrew water run, then a real batch.

---

## 9. Legacy / new switchover

**Whole-system choice (user, 2026-12-08 review):** there are exactly two modes, **Node-RED** or
**new system**. Each runs its own backend *and* its own interface, and only one runs at a time. No
mixed modes: the Node-RED dashboard is never pointed at the new backend, and the new GUI never runs
against Node-RED. So there is no compatibility layer (no legacy MQTT command topics, no
Node-RED-shaped API) to build or maintain.

- systemd units `brew-iod.service` and `brewd.service` declare **`Conflicts=nodered.service`**
  (and vice versa via a drop-in for `nodered.service`), so starting one stops the other.
- Helper `brewery-mode legacy|new`: stops the running side, drives **all outputs off** (GPIO and
  FreeWave), starts the other side, and makes the choice persistent across reboots.
- `brew-iod` refuses to start if a Node-RED process is running (belt and braces).
- The new GUI is served by `brewd`, so stopping the new system also takes its interface down;
  likewise the Node-RED dashboard goes away with Node-RED. A small static page served by whichever
  side is running shows the current mode, so a bookmarked URL for the other side doesn't look like a crash.
- The only time both are up is the phase 1 bring-up check: `brew-iod` in **read-only** mode
  (no outputs, no GUI) beside Node-RED, to compare readings. That is a test step, not a supported mode.
- Node-RED and its files are left untouched; the flows are kept in the repo under
  `legacy/node-red/` for reference.
- Data: recipes are not imported (decided, §0.6). Inventory starts fresh (decided; legacy `inventory.json`
  is not imported).

---

## 10. Code layout and build

```
Brewery-Controller/
  SPEC.md  ARCHITECTURE.md  README.md
  config/            site.example.json, secrets.example.json
  src/common/        json (cJSON), log, time, ipc, config
  src/iod/           main, gpio, i2c_ads1115, i2c_msp430, freewave, coriolis, interlocks, sim/
  src/brewd/         main, process, pid, sequencer/, recipes, inventory, batchlog, alarms,
                     mqtt, api, storage, email
  web/               index.html, js/, css/, vendor/ (preact, htm, uplot)
  third_party/       sqlite3, cJSON, civetweb, mosquitto (client lib)
  systemd/           brew-iod.service, brewd.service, brewery-mode
  tests/             unit/, scenarios/
  legacy/node-red/   flows.json, package.json, settings.js (no credentials)
  .github/workflows/ CI: build + tests on current gcc and on gcc 5.4 (Ubuntu 16.04 container)
  Makefile
```

- **C11, plain `make`**, warnings as errors, `-fsanitize` builds on the PC.
- Built **natively on the controller** (`git pull && make && sudo make install`) – no
  cross-compiler to maintain; the same tree builds on a PC for simulation and tests.
- Third-party code is vendored at fixed versions, so the EOL OS's missing dev packages don't
  matter.
- Licences: cJSON, CivetWeb, uPlot, Preact/htm – MIT; SQLite – public domain; libmodbus – LGPL
  (dynamic); libmosquitto – EPL/EDL. Compatible with a public repo.

---

## 11. Delivery plan

| Phase | Deliverable | Done when |
|---|---|---|
| 0 | Repo: SPEC, ARCHITECTURE, legacy flows (scrubbed), skeleton, Makefile, CI build on PC | Pushed after user review |
| 1 | `brew-iod` drivers + interlocks + sim; read-only mode on the controller | Readings match Node-RED's side by side (Node-RED stopped briefly for the serial port) |
| 2 | `brewd` core: process image, PID, manual control, API, minimal GUI (manual page + live charts), switchover script, FreeWave fail-safe set | Water test: fill, heat, pump, valves, all interlocks tripped deliberately |
| 3 | Sequencer + batch logging + alarms/email + state resume | Full AutoBrew in sim, then a water run, then a real batch |
| 4 | Recipes (designer + formulas) + inventory + batch summary | A batch brewed from a recipe entered in the new GUI |
| 5 | Still page + automation; kegerator & CO2 pages, alarms, leak detection (dashboard-only first) | Still run; a week of kegerator/CO2 history with alarms |
| 6 | Fermentation (remote MQTT fermenter), hop stand/first wort refinements, polish | As scoped later |

Legacy Node-RED stays the brew-day system until phase 3 passes a real batch.

---

## 12. Answers to the proposal questions (2026-12-08)

- **Q1. Element supply:** **11 kW** budget – two 5500 W elements may run flat out together; the
  average must not stay above 11 kW for more than ~1 min (240 V / 60 A breaker) → S9 + power
  scheduler (3.6).
- **Q2. Backups:** stay on the controller; code is on GitHub.
- **Q3. Inventory:** start fresh; legacy `inventory.json` not imported.
- **Q4. Interlock defaults:** RIMS min flow 0.5 GPM, **RIMS outlet max 200 °F**, HLT max 200 °F,
  **HLT fill max 10 min**, chill water max 90 min without renewal.

## 13. Decisions made in this proposal (flag any you disagree with)
Two daemons (I/O+safety / control+data) · Unix-socket JSON IPC · interlocks only force *off* and
never auto-restart heaters · hardware watchdog + FreeWave comm-timeout defaults · SQLite + CSV
storage · one `site.json` hardware map · CivetWeb HTTP/WebSocket · Preact+htm+uPlot GUI without a
build step · native build with vendored libraries · simulation with accelerated time · 1 s batch
logging (legacy 10 s) · no control of brewery outputs over MQTT initially.
Switchover is whole-system: Node-RED (flows + dashboard) **or** the new system (daemons + GUI), never mixed (§9).
