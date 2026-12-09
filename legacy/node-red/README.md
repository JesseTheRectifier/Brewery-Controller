# Legacy Node-RED brewery controller

The Node-RED system that has run the brewery (and still) up to the C rewrite. Kept here so it can
always be reinstalled and run instead of the new system (see `../../ARCHITECTURE.md` §9).

Snapshot taken 2026-12-08 from the controller (NanoPi NEO Air, Node-RED 2.2.2).

## Contents
| Path | Goes to (on the controller) |
|---|---|
| `flows.json` | `~/.node-red/flows.json` |
| `settings.js` | `~/.node-red/settings.js` |
| `package.json` | `~/.node-red/package.json` (`npm install` there for the extra nodes) |
| `brewery/getTemps.cpp` | `~/brewery/getTemps.cpp` – build with `g++ -o getTemps getTemps.cpp` |
| `brewery/brewery.config`, `brewery/fermenter.config` | `~/brewery/` |
| `brewery/nodered.config.example` | `~/brewery/nodered.config` (runtime state; history and inventory emptied) |

The flows also expect `~/brewery/recipes/` and `~/brewery/batches/` to exist, and WiringNP's
`gpio` command to be installed.

## Changed from the device copy
Identifying details were replaced before publishing. Put your own values back before running:

- MQTT topic prefixes → `BrewSite/…` (brewery) and `HomeSite/…` (scales).
- IP addresses → `192.0.2.x` placeholders (MQTT broker, Coriolis gateway, scale).
- Email address → `you@example.com`.
- `settings.js` `credentialSecret` → `CHANGE-ME`.
- `flows_cred.json` (SMTP password and other credentials) is **not** included. Re-enter the
  credentials in the Node-RED editor after installing.
