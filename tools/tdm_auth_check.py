#!/usr/bin/env python3
"""Linux/OpenSSL control-channel spike: real server/client processes, temporary PKI.

Not a game server or shipping certificate installer. No persistent private keys.
"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import selectors
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent


def command(args, *, data=None):
    result = subprocess.run(args, input=data, capture_output=True, timeout=30)
    if result.returncode:
        raise RuntimeError(f"command failed: {args[0]}: {result.stderr.decode(errors='replace')[-1500:]}")
    return result.stdout


def ca(folder, name):
    key, cert = folder / f"{name}.key", folder / f"{name}.crt"
    command(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
             "-nodes", "-keyout", str(key), "-out", str(cert), "-days", "1",
             "-subj", f"/CN={name}", "-addext", "basicConstraints=critical,CA:TRUE",
             "-addext", "keyUsage=critical,keyCertSign,cRLSign",
             "-addext", "subjectKeyIdentifier=hash"])
    return key, cert


def leaf(folder, name, authority, purpose):
    key, cert, csr = (folder / f"{name}.{suffix}" for suffix in ("key", "crt", "csr"))
    command(["openssl", "req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
             "-nodes", "-keyout", str(key), "-out", str(csr), "-subj", f"/CN={name}"])
    ext = folder / f"{name}.ext"
    ext.write_text(f"basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                   f"extendedKeyUsage={purpose}\nsubjectAltName=DNS:localhost\n"
                   "subjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n")
    command(["openssl", "x509", "-req", "-in", str(csr), "-CA", str(authority[1]),
             "-CAkey", str(authority[0]), "-CAcreateserial", "-out", str(cert),
             "-days", "1", "-extfile", str(ext)])
    return key, cert


def fingerprint(cert):
    public = command(["openssl", "x509", "-in", str(cert), "-pubkey", "-noout"])
    der = command(["openssl", "pkey", "-pubin", "-outform", "DER"], data=public)
    return hashlib.sha256(der).hexdigest()


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report", type=Path, default=ROOT / "out/tdm-validation/auth01.json")
    options = parser.parse_args()
    report = {"scope": "isolated Linux TLS1.3 control admission, entity binding, server shot-intent gating and config/Admin policy; serial exchanges, no UDP/gameplay/Admin commands",
              "openssl": command(["openssl", "version"]).decode().strip(),
              "recorded_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
              "base_commit": command(["git", "rev-parse", "HEAD"]).decode().strip(),
              "source_sha256": {str(path): hashlib.sha256((ROOT / path).read_bytes()).hexdigest()
                                for path in ("tools/tdm_auth_probe.cpp", "tools/tdm_auth_check.py",
                                             "src/net/tdm/participants.h", "src/net/tdm/handshake.h",
                                             "src/net/tdm/control_frame.h", "src/net/tdm/server_config.h", "src/net/tdm/admin_policy.h",
                                             "src/net/tdm/combat_authority.h", "src/net/tdm/combat_binding.h",
                                             "src/net/tdm/shot_pipeline.h")},
              "cases": []}
    with tempfile.TemporaryDirectory(prefix="tdm-auth-") as temp:
        folder = Path(temp)
        binary = folder / "tdm_auth_probe"
        include_candidates = [os.environ.get("TOML_INCLUDE_DIR", ""),
                              str(ROOT / "out/build/release/_deps/tomlplusplus-src/include"),
                              str(ROOT / "out/tdm-deps/tomlplusplus-src/include"), "/usr/include"]
        toml_include = next((path for path in include_candidates if path and
                             (Path(path) / "toml++/toml.hpp").is_file()), None)
        if toml_include is None:
            raise RuntimeError("set TOML_INCLUDE_DIR to the existing toml++ include directory")
        command(shlex.split(os.environ.get("CXX", "clang++")) +
                ["-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Isrc", "-isystem", toml_include,
                 str(ROOT / "tools/tdm_auth_probe.cpp"), "-lssl", "-lcrypto", "-o", str(binary)])
        trusted = ca(folder, "trusted")
        outsider = ca(folder, "outsider")
        server_key, server_cert = leaf(folder, "server", trusted, "serverAuth")
        client_key, client_cert = leaf(folder, "client", trusted, "clientAuth")
        bad_key, bad_cert = leaf(folder, "unknown-client", outsider, "clientAuth")
        ordinary_key, ordinary_cert = leaf(folder, "ordinary", trusted, "clientAuth")
        config_file = folder / "server.toml"
        example = (ROOT / "config/tdm/server.example.toml").read_text()
        configured = example.replace("identity/server.crt", str(server_cert)).replace(
            "identity/server.key", str(server_key)).replace("identity/client-ca.crt", str(trusted[1]))
        configured = configured.replace("keys = []", f'keys = ["{fingerprint(client_cert)}"]')
        config_file.write_text(configured)
        pin = fingerprint(server_cert)
        cases = [
            ("trusted", client_key, client_cert, "localhost", pin, "current", None),
            ("old-version", client_key, client_cert, "localhost", pin, "old-version", "version rejected"),
            ("untrusted-client", bad_key, bad_cert, "localhost", pin, "current", None),
            ("missing-client-certificate", "-", "-", "localhost", pin, "current", None),
            ("wrong-server-name", client_key, client_cert, "unexpected.invalid", pin, "current", "TLS handshake rejected"),
            ("wrong-server-pin", client_key, client_cert, "localhost", "0" * 64, "current", "server pin rejected"),
            ("fragmented-hello", client_key, client_cert, "localhost", pin, "fragmented", None),
            ("oversized-frame", client_key, client_cert, "localhost", pin, "invalid-frame", "admission read failed"),
            ("ordinary-client", ordinary_key, ordinary_cert, "localhost", pin, "current", None),
            ("invalid-config-reload", client_key, client_cert, "localhost", pin, "current", None),
            ("revoked-admin", client_key, client_cert, "localhost", pin, "current", None),
            ("trusted-after-rejections", client_key, client_cert, "localhost", pin, "current", None),
        ]
        server = subprocess.Popen([str(binary), "server", str(server_cert), str(server_key),
                                   str(trusted[1]), str(len(cases)), str(config_file)], stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True)
        try:
            with selectors.DefaultSelector() as ready:
                ready.register(server.stdout, selectors.EVENT_READ)
                if not ready.select(5):
                    raise RuntimeError("server did not publish port")
            first = server.stdout.readline().strip()
            if not first.startswith("PORT "):
                raise RuntimeError(f"invalid server startup: {first}; {server.stderr.read()}")
            port = first.split()[1]
            for name, key, cert, hostname, expected_pin, version, reason in cases:
                if name == "invalid-config-reload":
                    config_file.write_text("invalid TOML!")
                elif name == "revoked-admin":
                    config_file.write_text(configured.replace(f'keys = ["{fingerprint(client_cert)}"]', 'keys = []'))
                result = subprocess.run([str(binary), "client", str(cert), str(key), str(trusted[1]),
                                         port, hostname, expected_pin, version], capture_output=True,
                                        text=True, timeout=10)
                sequences = {"trusted": 1, "fragmented-hello": 2, "ordinary-client": 3,
                             "invalid-config-reload": 4, "revoked-admin": 5, "trusted-after-rejections": 6}
                accepted = name in sequences
                if (result.returncode == 0) != accepted:
                    raise RuntimeError(f"{name}: unexpected outcome: {result.stdout} {result.stderr}")
                if reason and reason not in result.stderr:
                    raise RuntimeError(f"{name}: wrong rejection: {result.stderr}")
                if accepted:
                    sequence = sequences[name]
                    if f"connection={sequence} slot=0" not in result.stdout:
                        raise RuntimeError(f"{name}: incorrect admission: {result.stdout}")
                report["cases"].append({"name": name, "accepted": accepted,
                                         "output": result.stdout.strip(), "error": result.stderr.strip()})
            output, errors = server.communicate(timeout=10)
            if server.returncode:
                raise RuntimeError(f"server failed: {output} {errors}")
            lines = output.splitlines()
            if len(lines) != len(cases) or sum(line.startswith("ADMITTED ") for line in lines) != 6:
                raise RuntimeError(f"server outcomes mismatch: {output}")
            expected_outcomes = ["ADMITTED ", "VERSION_REJECT ", "TLS_REJECT ", "TLS_REJECT ",
                                 "TLS_REJECT ", "CONTROL_REJECT ", "ADMITTED ", "CONTROL_REJECT ",
                                 "ADMITTED ", "ADMITTED ", "ADMITTED ", "ADMITTED "]
            entity_ids = []
            for line, expected, case in zip(lines, expected_outcomes, cases):
                if not line.startswith(expected):
                    raise RuntimeError(f"wrong server rejection stage: {line}; expected {expected}")
                if line.startswith("ADMITTED "):
                    if f"principal={fingerprint(case[2])} " not in line or "remaining=0" not in line:
                        raise RuntimeError(f"unverified principal or leaked slot: {line}")
                    fields = dict(token.split("=", 1) for token in line.split()[1:])
                    entity_id = int(fields.get("entity", "0"))
                    if entity_id <= 0 or entity_id in entity_ids or fields.get("generation") != "1" or fields.get("binding_revoked") != "1" or fields.get("entities") != "0":
                        raise RuntimeError(f"entity binding leaked or was inherited: {line}")
                    if any(fields.get(key) != value for key, value in {
                            "pipeline_queries": "2", "ammo": "0", "replay_refused": "1",
                            "cooldown_refused": "1", "pipeline_revoked": "1"}.items()):
                        raise RuntimeError(f"server shot-intent gating failed: {line}")
                    entity_ids.append(entity_id)
                    expected_admin = 1 if case[0] in ("trusted", "fragmented-hello", "invalid-config-reload") else 0
                    expected_revision = 2 if case[0] in ("revoked-admin", "trusted-after-rejections") else 1
                    expected_reload = "invalid" if case[0] == "invalid-config-reload" else "valid"
                    if f"admin={expected_admin} config_revision={expected_revision} reload={expected_reload}" not in line:
                        raise RuntimeError(f"nontransactional authorization: {line}")
                elif "participants=0" not in line or "entities=0" not in line:
                    raise RuntimeError(f"rejection mutated participants: {line}")
            report["server"] = lines
            report["bound_entities"] = entity_ids
            report["binding_revocations"] = len(entity_ids)
            report["shot_pipeline_exchanges"] = len(entity_ids)
            report["shot_pipeline_backend"] = "empty server fixture, no native raycast or gameplay wire"
        finally:
            if server.poll() is None:
                server.terminate()
                try:
                    server.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait(timeout=3)
    report["passed"] = True
    options.report.parent.mkdir(parents=True, exist_ok=True)
    options.report.write_text(json.dumps(report, indent=2) + "\n")
    print(f"AUTH01: {len(report['cases'])} real TLS process cases passed; report: {options.report}")


if __name__ == "__main__":
    os.chdir(ROOT)
    run()
