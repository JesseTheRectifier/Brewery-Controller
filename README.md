# Brewery-Controller
Code to run on custom hardware providing an interface to various control and measurement peripherals in a home brewery. Contains control logic for automated brewing, recipe entry, logging, etc.

## Status

Rewrite of the Node-RED brewery controller in C with a new web GUI. Read in this order:

- [`SPEC.md`](SPEC.md) – what the system does (requirements, hardware, legacy behaviour).
- [`ARCHITECTURE.md`](ARCHITECTURE.md) – how it is built, and the delivery plan (§11).
- [`legacy/node-red/`](legacy/node-red/) – the Node-RED system that runs the brewery today.

Only one system runs at a time: Node-RED (flows + dashboard) **or** the new system
(`brew-iod` + `brewd` + GUI). Switch with `brewery-mode legacy|new`.

## Build

Needs gcc (5.4 or newer) and make; all libraries are vendored in `third_party/`.

```sh
make            # build/brew-iod, build/brewd
make test       # unit tests
make smoke      # brew-iod --sim + brewd talking over the socket, heartbeat interlock S6
```

Try it on a PC (Linux or WSL):

```sh
build/brew-iod --sim --socket /tmp/iod.sock &
build/brewd --socket /tmp/iod.sock -v
```

## Layout

| Path | Contents |
|---|---|
| `src/common/` | logging, clocks, line buffer, socket protocol |
| `src/iod/` | `brew-iod`: hardware drivers, safety interlocks, simulator |
| `src/brewd/` | `brewd`: control, sequencer, storage, MQTT, API |
| `web/` | GUI (static files served by `brewd`) |
| `config/` | `site.example.json` hardware map, `secrets.example.json` |
| `systemd/` | units and the `brewery-mode` switch |
| `tests/` | unit tests and the smoke test |
| `third_party/` | vendored libraries (see its README) |

