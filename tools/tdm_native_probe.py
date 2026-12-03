#!/usr/bin/env python3
"""Run the explicit native bootstrap probe in its own Xvfb/process group.

This is not a playable TDM server or a headless-server proof.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import selectors
import signal
import shutil
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent


def stop_group(process):
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        pass
    try:
        process.wait(timeout=3)
    except subprocess.TimeoutExpired:
        pass
    # A relaunched game can outlive the original process-group leader. Give
    # its signal handler time to flush the summary before forcing termination.
    time.sleep(1)
    try:
        os.killpg(process.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    process.wait(timeout=3)


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=int, default=35)
    parser.add_argument("--proxies", action="store_true", help="exercise two native-only cosmetic proxies")
    parser.add_argument("--procedural", action="store_true", help="exercise distinct crouch/aim procedural states on both proxies")
    parser.add_argument("--transitions", action="store_true", help="validate cosmetic recoil/reload/death transitions; requires --procedural")
    parser.add_argument("--lifecycle", action="store_true", help="validate two native map restarts and proxy recreation; requires --proxies and >=55 seconds")
    parser.add_argument("--combat", action="store_true", help="validate diagnostic entity combat with native body rigs and map occlusion; requires --proxies")
    parser.add_argument("--shots", action="store_true", help="validate shot pipeline with native body rigs and occlusion; requires --proxies")
    parser.add_argument("--bin", type=Path, default=ROOT / "out/build/release/BLACK")
    options = parser.parse_args()
    if not 15 <= options.seconds <= 300:
        parser.error("--seconds must be within 15..300")
    if options.procedural and not options.proxies:
        parser.error("--procedural requires --proxies")
    if options.transitions and not options.procedural:
        parser.error("--transitions requires --procedural")
    if options.transitions and options.seconds < 35:
        parser.error("--transitions requires at least 35 seconds")
    if options.lifecycle and (not options.proxies or options.transitions or options.seconds < 55):
        parser.error("--lifecycle requires --proxies, >=55 seconds, and a separate run from --transitions")
    if options.combat and (not options.proxies or options.procedural or options.transitions or options.lifecycle or options.seconds < 35):
        parser.error("--combat requires --proxies, >=35 seconds, and a separate run from procedural/transitions/lifecycle")
    if options.shots and (not options.proxies or options.combat or options.procedural or options.transitions or options.lifecycle or options.seconds < 35):
        parser.error("--shots requires --proxies, >=35 seconds, and a separate run from other variants")
    binary = options.bin.resolve(strict=True)
    binary_digest = hashlib.sha256(binary.read_bytes()).hexdigest()
    source_files = ("tools/tdm_native_probe.py", "src/game/tdm_native_probe.cpp", "src/game/tdm_native_probe.h",
                    "src/common/main_sdl.cpp", "src/common/game_info.cpp", "src/game/mouse.cpp",
                    "src/game/multiplayer.cpp", "src/game/coop_world.cpp",
                    "src/game/coop_body.cpp", "src/game/coop_body.h",
                    "src/game/coop_pose.cpp", "src/game/coop_pose.h",
                    "src/game/coop_mission.cpp", "src/game/tdm_lifecycle_probe.cpp", "src/game/tdm_lifecycle_probe.h",
                    "src/game/tdm_combat_probe.cpp", "src/game/tdm_combat_probe.h",
                    "src/net/tdm/combat_authority.h", "src/game/coop_pvp_pure.h",
                    "src/game/tdm_shot_probe.cpp", "src/game/tdm_shot_probe.h", "src/game/tdm_hitscan.h",
                    "src/net/tdm/combat_binding.h", "src/net/tdm/shot_pipeline.h", "src/net/tdm/participants.h")
    source_hashes = {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest() for name in source_files}
    validation = ROOT / "out/tdm-validation"
    validation.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="native-probe-", dir=validation))
    # Catch ambiguous/missing-value cases before entering any graphics runtime.
    for args in (["--tdm-server-probe", "--host"], ["--connect", "--tdm-server-probe"],
                 ["--tdm-server-probe", "--connect"],
                 ["--name", "--tdm-server-probe", "--host"], ["--connect", "--tdm-proxy-probe"]):
        result = subprocess.run([str(binary), *args], capture_output=True, text=True, timeout=5)
        if result.returncode != 2 or "cannot be combined" not in result.stderr:
            raise RuntimeError(f"exclusive probe CLI failed: {args}: {result.stderr}")
    environment = os.environ.copy()
    for name in tuple(environment):
        if name.startswith(("BLACK_COOP_", "BLACK_PVP_", "BLACK_TDM_")):
            environment.pop(name)
    if options.procedural:
        environment["BLACK_TDM_PROBE_POSE"] = "1"
    if options.transitions:
        environment["BLACK_TDM_PROBE_TRANSITIONS"] = "1"
    if options.lifecycle:
        environment["BLACK_TDM_PROBE_LIFECYCLE"] = "1"
    if options.combat:
        environment["BLACK_TDM_PROBE_COMBAT"] = "1"
    if options.shots:
        environment["BLACK_TDM_PROBE_SHOTS"] = "1"
    # Xvfb chooses a free display and writes the number to this private pipe.
    read_fd, write_fd = os.pipe()
    xvfb = game = None
    try:
        with (folder / "xvfb.log").open("wb") as xlog:
            xvfb = subprocess.Popen(["Xvfb", "-displayfd", str(write_fd), "-screen", "0", "1280x720x24"],
                                    pass_fds=(write_fd,), stdout=xlog, stderr=xlog, start_new_session=True)
        os.close(write_fd)
        write_fd = None
        with selectors.DefaultSelector() as ready:
            ready.register(read_fd, selectors.EVENT_READ)
            if not ready.select(5):
                raise RuntimeError("Xvfb did not publish display")
        display = os.read(read_fd, 64).decode().strip()
        if not display.isdigit():
            raise RuntimeError("invalid Xvfb display")
        environment["DISPLAY"] = f":{display}"
        with (folder / "game.log").open("wb") as log:
            flag = "--tdm-proxy-probe" if options.proxies else "--tdm-server-probe"
            game = subprocess.Popen([str(binary), flag], env=environment,
                                    stdout=log, stderr=log, start_new_session=True, cwd=ROOT)
            time.sleep(options.seconds)
            if options.proxies and shutil.which("import"):
                capture = subprocess.run(["import", "-display", environment["DISPLAY"], "-window", "root",
                                          str(folder / "proxies.png")], capture_output=True, timeout=10)
                (folder / "capture.log").write_bytes(capture.stderr)
            stop_group(game)
            game = None
    finally:
        os.close(read_fd)
        if write_fd is not None:
            os.close(write_fd)
        if game is not None:
            stop_group(game)
        if xvfb is not None:
            stop_group(xvfb)
    text = (folder / "game.log").read_text(errors="replace")
    failures = []
    if "Caught signal" in text or "Segmentation fault" in text:
        failures.append("native crash")
    if "legacy_network=offline network_participants=0 listener=none" not in text:
        failures.append("missing isolated startup")
    if "Server started on port" in text or "Sent JoinRequest" in text or "coop: enabled" in text:
        failures.append("legacy networking enabled")
    pumps = re.findall(r"tdm_probe: pump=(\d+) elapsed_ms=(\d+) network_participants=(\d+) native_ticks=(\d+)", text)
    if len(pumps) < 3 or any(int(p[2]) != 0 for p in pumps):
        failures.append("missing service progress or unexpected participant")
    elif int(pumps[-1][0]) <= int(pumps[0][0]) or int(pumps[-1][1]) <= int(pumps[0][1]):
        failures.append("service pump did not advance")
    if not pumps or int(pumps[-1][1]) < (options.seconds - 4) * 1000:
        failures.append("no service heartbeat near the end of the requested interval")
    if hashlib.sha256(binary.read_bytes()).hexdigest() != binary_digest:
        failures.append("binary changed during probe")
    for name, digest in source_hashes.items():
        if hashlib.sha256((ROOT / name).read_bytes()).hexdigest() != digest:
            failures.append(f"source changed during probe: {name}")
    samples = re.findall(r"tdm_probe: world=([0-9A-Fa-f]+) frame=(\d+).*native_protagonist=(\w+) "
                         r"enumerated_live_actors=(\d+) blocked=(\d+) collision=(\w+) fraction=([^ ]+)", text)
    if len(samples) < 2 or len({sample[1] for sample in samples}) < 2:
        failures.append("native world did not advance")
    if not any(sample[5] == "hit" for sample in samples):
        failures.append("no validated native geometry hit")
    if any(sample[3] != "0" for sample in samples):
        failures.append("live actors remain in the audited native enumerator")
    if not any(int(sample[4]) > 0 for sample in samples):
        failures.append("campaign spawn block was not observed")
    proxy_samples = re.findall(r"tdm_probe: proxies frame=(\d+) samples=(\d+) isolated=(\d+)", text)
    if options.proxies and not options.combat and not options.shots:
        summary = re.findall(r"proxy_samples=(\d+) proxy_failures=(\d+)", text)
        if not summary or int(summary[-1][0]) < 30 or int(summary[-1][1]) != 0:
            failures.append("two native proxy poses were not stable/isolated")
        if not proxy_samples or any(sample[2] != "1" for sample in proxy_samples):
            failures.append("missing independent proxy observations")
    if options.procedural and ("procedural_pose=on" not in text or "coop: anim what=drive" not in text):
        failures.append("procedural proxy layer did not run")
    transitions = re.findall(r"tdm_probe: transitions_summary evidence=(\d+) required=(\d+) samples=(\d+) failures=(\d+)", text)
    if options.transitions:
        if not transitions or transitions[-1][0:2] != ("2047", "2047") or int(transitions[-1][2]) < 30 or int(transitions[-1][3]) != 0:
            failures.append("cosmetic recoil/reload/death transitions incomplete or not isolated")
    lifecycle = re.findall(r"tdm_lifecycle: summary requests=(\d+) teardowns=(\d+) detached=(\d+) recreated=(\d+) settled=(\d+) failures=(\d+)", text)
    if options.lifecycle and (not lifecycle or lifecycle[-1] != ("2", "2", "2", "2", "2", "0")):
        failures.append("two native teardown/recreation cycles did not settle cleanly")
    combat = re.findall(r"tdm_combat: summary evidence=(\d+) required=(\d+) pairs=(\d+) failures=(\d+) wall_queries=(\d+)", text)
    if options.combat and (not combat or combat[-1][0:2] != ("2047", "2047") or int(combat[-1][2]) < 60 or combat[-1][3] != "0" or int(combat[-1][4]) == 0):
        failures.append("diagnostic entity combat/occlusion authority proof incomplete")
    shots = re.findall(r"tdm_shots: summary evidence=(\d+) required=(\d+) pairs=(\d+) failures=(\d+) native_queries=(\d+) backend_queries=(\d+)", text)
    if options.shots and (not shots or shots[-1][0:2] != ("4095", "4095") or int(shots[-1][2]) < 90 or shots[-1][3] != "0" or int(shots[-1][4]) == 0 or int(shots[-1][5]) < 6):
        failures.append("native shot pipeline/nearest-body/occlusion proof incomplete")
    if "tdm_probe: summary" not in text:
        failures.append("missing shutdown summary")
    report = {"passed": not failures, "scope": ("native shot pipeline with diagnostic entities; no connected clients" if options.shots else "experimental entity combat authority; no listener or connected clients" if options.combat else "partial native bootstrap; no listener, participants or combat"),
              "binary_sha256": binary_digest, "source_sha256": source_hashes,
              "last_service_elapsed_ms": int(pumps[-1][1]) if pumps else None,
              "protagonist_removal_proved": False, "native_only_proxies": options.proxies and not options.procedural and not options.combat and not options.shots,
              "procedural_proxies": options.procedural or options.combat or options.shots,
              "cosmetic_transitions": options.transitions,
              "native_restart_lifecycle": options.lifecycle,
              "entity_combat_authority": options.combat,
              "native_shot_pipeline": options.shots,
              "shot_counts": list(shots[-1]) if shots else None,
              "combat_counts": list(combat[-1]) if combat else None,
              "lifecycle_counts": list(lifecycle[-1]) if lifecycle else None,
              "transition_evidence": int(transitions[-1][0]) if transitions else None,
              "proxy_observations": len(proxy_samples),
              "seconds": options.seconds, "pump_samples": len(pumps), "world_samples": len(samples),
              "native_protagonist_observed": any(sample[2] == "present" for sample in samples),
              "failures": failures}
    (folder / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    if failures:
        raise RuntimeError(f"probe failed: {'; '.join(failures)}; evidence: {folder}")
    print(f"Native bootstrap probe passed (partial, protagonist retained); evidence: {folder}")


if __name__ == "__main__":
    run()
