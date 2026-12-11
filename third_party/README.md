# Vendored libraries

Sources are copied in unmodified so the controller (Ubuntu 16.04, gcc 5.4, no dev packages) can
build with plain `make`. Update by replacing the files and noting the version here.

| Library | Version | License | Used by | Status |
|---|---|---|---|---|
| [cJSON](https://github.com/DaveGamble/cJSON) | 1.7.18 | MIT | config, IPC, API | vendored |
| SQLite amalgamation | – | public domain | brewd storage | phase 3 |
| CivetWeb | – | MIT | brewd HTTP/WebSocket API | phase 2 |
| libmosquitto (client) | – | EPL-2.0 / EDL-1.0 | brewd MQTT | phase 2 |
| Preact, htm, uPlot | – | MIT | web GUI | phase 2 |

Modbus is not vendored: `src/iod/modbus.c` is a small RTU master (ARCHITECTURE §3.2).
