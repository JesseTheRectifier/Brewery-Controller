#!/usr/bin/env python3
"""Scenario tests against brew-iod --sim (ARCHITECTURE 8).

Plays the part of brewd over the control socket: heartbeats, output requests, simulator faults,
and checks snapshots and events for the interlocks S1, S3, S6, S7, S9 (scheduler), S10.

    python3 -I tests/sim_test.py build
"""
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time

BIN = sys.argv[1] if len(sys.argv) > 1 else "build"
SCALE = 60


class Iod:
    def __init__(self, sock_path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        for _ in range(50):
            try:
                self.s.connect(sock_path)
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise RuntimeError("cannot connect to brew-iod")
        self.buf = b""
        self.snapshot = None
        self.events = []
        self.hello = None
        self.lock = threading.Lock()
        self.heartbeat = True
        self.alive = True
        threading.Thread(target=self._reader, daemon=True).start()
        threading.Thread(target=self._beat, daemon=True).start()
        self.send(type="hello", proto=1, role="brewd")

    def send(self, **msg):
        self.s.sendall((json.dumps(msg) + "\n").encode())

    def _beat(self):
        seq = 0
        while self.alive:
            if self.heartbeat:
                seq += 1
                try:
                    self.send(type="heartbeat", seq=seq)
                except OSError:
                    return
            time.sleep(0.5)

    def _reader(self):
        while self.alive:
            try:
                data = self.s.recv(65536)
            except OSError:
                return
            if not data:
                return
            self.buf += data
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                m = json.loads(line)
                with self.lock:
                    if m["type"] == "snapshot":
                        self.snapshot = m
                    elif m["type"] == "event":
                        self.events.append(m)
                    elif m["type"] == "hello":
                        self.hello = m

    def wait(self, what, pred, timeout=10):
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                snap = self.snapshot
                events = list(self.events)
            try:
                if pred(snap, events):
                    return snap, events
            except (KeyError, TypeError):
                pass
            time.sleep(0.1)
        fail(f"timed out waiting for: {what}\nlast snapshot: {json.dumps(snap, indent=1)[:3000]}\n"
             f"events: {events}")

    def next_snapshot(self):
        with self.lock:
            seq = self.snapshot["seq"] if self.snapshot else 0
        return self.wait("next snapshot", lambda s, e: s and s["seq"] > seq)[0]

    def clear_events(self):
        with self.lock:
            self.events.clear()


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def has_event(events, event, target, reason=None):
    return any(e["event"] == event and e.get("target") == target and
               (reason is None or reason in e.get("reasons", "").split()) for e in events)


def main():
    tmp = tempfile.mkdtemp()
    sock = os.path.join(tmp, "iod.sock")
    log = open(os.path.join(tmp, "iod.log"), "w+")
    proc = subprocess.Popen([os.path.join(BIN, "brew-iod"), "--sim", "--time-scale", str(SCALE),
                             "--config", "config/site.example.json", "--socket", sock],
                            stderr=log)
    ok = False
    try:
        run(Iod(sock))
        ok = True
    finally:
        proc.terminate()
        proc.wait(timeout=5)
        if not ok:
            log.seek(0)
            print("--- brew-iod log\n" + log.read())
    print("sim scenarios passed")


def run(iod):
    iod.wait("hello", lambda s, e: iod.hello and iod.hello["mode"] == "sim")
    s = iod.wait("heartbeat accepted", lambda s, e: s and s["heartbeat_ok"])[0]
    print("ok   connect, hello, heartbeat")
    if s["temps"]["T2"]["f"] is None or s["meters"]["MMI2"]["temp_f"] is None:
        fail("sim temperatures missing")

    # S1: RIMS without mash flow is refused.
    iod.clear_events()
    iod.send(type="request", heater="rims", duty=0.5)
    iod.wait("RIMS refused (S1)", lambda s, e: has_event(e, "refused", "rims", "S1"))
    print("ok   S1 refuses RIMS with no mash flow")

    # Fill the HLT (S7 closes the fill valve at the float), fill the MLT, then start the mash pump.
    iod.clear_events()
    iod.send(type="request", coil="hlt_fill_valve", on=True)
    iod.wait("HLT fill closed by float (S7)",
             lambda s, e: has_event(e, "interlock", "hlt_fill_valve", "S7"), timeout=20)
    s = iod.next_snapshot()
    if s["freewave"]["coils"]["hlt_fill_valve"]["want"] or not s["freewave"]["di"]["hlt_full_float"]:
        fail("HLT fill valve should be closed with the float up")
    print("ok   S7 closes the HLT fill valve when the HLT is full")

    iod.send(type="request", coil="hlt_pump", on=True)
    iod.wait("MLT has water", lambda s, e: s["freewave"]["ai"]["mlt_level"]["v"] > 8, timeout=20)
    iod.send(type="request", coil="hlt_pump", on=False)
    iod.send(type="request", coil="mash_pump", on=True)
    iod.wait("mash flow", lambda s, e: s["meters"]["MMI1"]["flow_gpm"] >= 0.5)
    time.sleep(2.5)                                    # S1 hold time (real seconds)
    iod.next_snapshot()
    time.sleep(0.3)

    # Budget: RIMS 50 %, kettle 100 %, HLT 100 % -> HLT limited to 50 %.
    iod.clear_events()
    iod.send(type="request", heater="rims", duty=0.5)
    iod.send(type="request", heater="kettle", duty=1.0)
    iod.send(type="request", heater="hlt", duty=1.0)
    s = iod.wait("power scheduled", lambda s, e: s["heaters"]["hlt"]["granted"] > 0)[0]
    h = s["heaters"]
    if [e for e in iod.events if e["event"] == "refused"]:
        fail(f"unexpected refusal: {iod.events}")
    if not (h["rims"]["granted"] == 0.5 and h["kettle"]["granted"] == 1.0 and
            h["hlt"]["granted"] == 0.5 and h["hlt"]["limited"]):
        fail(f"budget sharing wrong: {h}")
    print("ok   S9 scheduler: RIMS 50 %, kettle 100 %, HLT limited to 50 %")
    iod.send(type="request", heater="hlt", duty=0.2)   # keep the HLT well below S4's 200 F
    time.sleep(3)
    s = iod.next_snapshot()
    if s["power"]["avg_w"] > s["power"]["budget_w"] or s["power"]["s9_tripped"]:
        fail(f"average power over budget: {s['power']}")

    # S10: can't switch OUT3 to the still while RIMS is on.
    iod.clear_events()
    iod.send(type="request", still_mode=True)
    iod.wait("still mode refused (S10)", lambda s, e: has_event(e, "refused", "still_mode", "S10"))
    print("ok   S10 refuses an OUT3 mode change while RIMS is on")

    # S3: RIMS outlet thermistor fails open.
    iod.clear_events()
    iod.send(type="sim", fault="rims_outlet_temp", mode="open")
    iod.wait("RIMS off on sensor fault (S3)", lambda s, e: has_event(e, "interlock", "rims", "S3"))
    s = iod.next_snapshot()
    if s["heaters"]["rims"]["request"] != 0 or s["temps"]["T4"]["fault"] != "open":
        fail("RIMS request should be dropped and T4 shown open")
    iod.send(type="sim", clear=True)
    print("ok   S3 drops RIMS when T4 fails open")

    # S1: a short mash-meter dropout is ridden out; a lost meter stops RIMS once stale.
    iod.wait("T4 back", lambda s, e: s["temps"]["T4"]["f"] is not None)
    time.sleep(0.3)                                    # next interlock pass clears S3
    iod.send(type="request", heater="rims", duty=0.3)
    time.sleep(0.5)
    iod.clear_events()
    iod.send(type="sim", fault="mash_meter", mode="lost")
    time.sleep(2)
    s = iod.next_snapshot()
    if s["heaters"]["rims"]["request"] != 0.3 or iod.events:
        fail(f"a 2 s meter dropout should not stop RIMS: {iod.events}")
    if s["meters"]["MMI1"]["ok"] or s["meters"]["MMI1"]["flow_gpm"] is None:
        fail("MMI1 should show a failed poll but a still-fresh flow")
    iod.wait("RIMS off once mash flow is stale (S1)",
             lambda s, e: has_event(e, "interlock", "rims", "S1"), timeout=8)
    s = iod.next_snapshot()
    if s["meters"]["MMI1"]["flow_gpm"] is not None:
        fail("stale mash flow should be reported as null")
    iod.send(type="sim", clear=True)
    iod.wait("mash flow back", lambda s, e: s["meters"]["MMI1"]["flow_gpm"] >= 0.5)
    time.sleep(2.5)                                    # S1 hold time
    iod.send(type="request", heater="rims", duty=0.3)
    iod.wait("RIMS accepted again", lambda s, e: s["heaters"]["rims"]["request"] == 0.3)
    print("ok   S1 rides out a 2 s meter dropout, stops RIMS when the meter is lost")

    # S1: mash pump stops -> RIMS off.
    iod.clear_events()
    iod.send(type="request", coil="mash_pump", on=False)
    iod.wait("RIMS off on flow loss (S1)", lambda s, e: has_event(e, "interlock", "rims", "S1"))
    print("ok   S1 drops RIMS when mash flow stops")

    # S6: brewd stops sending heartbeats -> heaters off, chill water closed.
    iod.send(type="request", coil="chill_water_valve", on=True)
    iod.clear_events()
    iod.heartbeat = False
    _, e = iod.wait("S6", lambda s, e: has_event(e, "interlock", "hlt", "S6") and
                    has_event(e, "interlock", "kettle", "S6") and
                    has_event(e, "interlock", "chill_water_valve", "S6"), timeout=10)
    s = iod.next_snapshot()
    if s["heartbeat_ok"] or any(s["heaters"][k]["request"] for k in ("hlt", "kettle", "rims")):
        fail("heaters should be off after heartbeat loss")
    if s["freewave"]["coils"]["chill_water_valve"]["want"]:
        fail("chill water should close on heartbeat loss")
    print("ok   S6 heartbeat loss: heaters off, chill water closed")

    iod.heartbeat = True
    iod.wait("heartbeat back", lambda s, e: s["heartbeat_ok"])
    iod.send(type="request", heater="hlt", duty=0.4)
    iod.wait("HLT accepted again", lambda s, e: s["heaters"]["hlt"]["request"] == 0.4)
    print("ok   heaters only come back when brewd asks again")
    iod.alive = False


if __name__ == "__main__":
    main()
