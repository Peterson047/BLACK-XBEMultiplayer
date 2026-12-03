#!/usr/bin/env python3
"""Provision private Linux TDM instances, check local assets, or launch one role.

No game files are downloaded/extracted and no existing credentials are replaced.
The current Server still needs native game resources, graphics and its internal
protagonist. This tool does not turn it into a headless or packaged server.
"""
import argparse
import fcntl
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import shlex
import shutil
import subprocess
import sys
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = Path(__file__).resolve()
ESSENTIALS = ("GlobData.bin", "levels/level_00/LevelDat.bin", "levels/level_00/Collide.awd",
              "levels/level_00/Level.awd", "levels/level_00/Unit_01.bin")


def command(arguments, data=None):
    result = subprocess.run(arguments, input=data, capture_output=True, timeout=30)
    if result.returncode:
        raise ValueError(f"{arguments[0]} failed; no credentials were overwritten")
    return result.stdout


def write_new(path, text, mode=0o600):
    with path.open("x", encoding="utf-8") as output:
        output.write(text)
    path.chmod(mode)


def quoted(value):
    return json.dumps(str(value), ensure_ascii=False)


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def fingerprint(certificate):
    public = command(["openssl", "x509", "-in", str(certificate), "-pubkey", "-noout"])
    der = command(["openssl", "pkey", "-pubin", "-outform", "DER"], public)
    return hashlib.sha256(der).hexdigest()


def expected_revision(binary, explicit=None):
    if explicit:
        if not re.fullmatch(r"[a-fA-F0-9]{40}", explicit):
            raise ValueError("--expected-xbe-sha1 must contain 40 hex digits")
        return explicit.lower()
    image = binary.parent / "Black_xbe.cpp"
    if image.is_file():
        match = re.search(r'kImageSha1\[\]\s*=\s*"([a-fA-F0-9]{40})"', image.read_text())
        if match:
            return match[1].lower()
    raise ValueError("cannot identify compiled XBE revision; supply --expected-xbe-sha1 from this build")


def compatible_xbe(contents, expected):
    original = hashlib.sha1(contents).hexdigest()
    if original == expected:
        return original
    if original != "796ad8369354e48aa15644d4707dd70bd3bc3b4c":
        return None
    # Same bounded patch format as FindGame::ConvertEurope. Apply to memory,
    # never overwrite/extract the user's ISO or XBE and require the final hash.
    patch = (ROOT / "src/common/europe.patch").read_bytes()
    cursor = 0

    def number():
        nonlocal cursor
        value = 0
        for shift in range(0, 64, 7):
            if cursor >= len(patch):
                raise ValueError("truncated Europe conversion patch")
            byte = patch[cursor]; cursor += 1
            value |= (byte & 127) << shift
            if byte < 128:
                return value
        raise ValueError("invalid Europe conversion patch")

    result, read = bytearray(), 0
    while cursor < len(patch):
        count, changes = number(), number()
        if read + count > len(contents) or len(result) + count > 32 * 1024 * 1024:
            raise ValueError("Europe patch exceeds input/output bounds")
        start = len(result); result.extend(contents[read:read + count]); offset = 0
        for _ in range(changes):
            offset += number()
            if offset >= count or cursor >= len(patch):
                raise ValueError("invalid Europe patch change")
            result[start + offset] = (result[start + offset] + patch[cursor]) & 255
            cursor += 1; offset += 1
        extra = number()
        if cursor + extra > len(patch) or len(result) + extra > 32 * 1024 * 1024:
            raise ValueError("invalid Europe patch extra data")
        result.extend(patch[cursor:cursor + extra]); cursor += extra
        move = number(); read += count
        read += -(move >> 1) - 1 if move & 1 else move >> 1
        if not 0 <= read <= len(contents):
            raise ValueError("invalid Europe patch seek")
    return original if hashlib.sha1(result).hexdigest() == expected else None


def preflight(binary, assets, expected):
    binary = binary.resolve(strict=True)
    assets = assets.resolve(strict=True)
    if not binary.is_file() or not os.access(binary, os.X_OK):
        raise ValueError("BLACK binary must be an executable regular file")
    if not assets.is_dir():
        raise ValueError("assets must be a directory containing your local game files")
    with binary.open("rb") as image:
        if image.read(4) != b"\x7fELF":
            raise ValueError("this launcher currently supports Linux ELF builds only")
    warnings = []
    cache = binary.parent / "CMakeCache.txt"
    if cache.is_file() and "BLACK_TDM_TLS:BOOL=ON" not in cache.read_text():
        raise ValueError("rebuild with -DBLACK_TDM_TLS=ON before launching these roles")
    # Match FindGame's extracted-first selection. An unrelated loose XBE does
    # not approve an ISO; the XBE INSIDE the selected ISO must match this build.
    loose = assets / "default.xbe"
    if loose.is_file() and (assets / "GlobData.bin").is_file():
        original = compatible_xbe(loose.read_bytes(), expected)
        if original:
            missing = [name for name in ESSENTIALS if not (assets / name).is_file()]
            if missing:
                raise ValueError("extracted game resources missing: " + ", ".join(missing))
            return {"source": str(assets), "layout": "extracted", "xbe_sha1": expected,
                    "original_xbe_sha1": original, "warnings": warnings}
        warnings.append("loose extracted XBE does not match; checking disc images")
    from extract_mp_map import XboxIso
    errors = []
    for image in sorted(assets.iterdir()):
        if image.suffix.lower() != ".iso" or not image.is_file():
            continue
        disc = None
        try:
            disc = XboxIso(str(image))
            executable = disc.find(["default.xbe"])
            if executable is None or executable.is_dir or executable.size > 32 * 1024 * 1024:
                raise ValueError("missing/bad default.xbe")
            disc.file.seek(executable.offset)
            contents = disc.file.read(executable.size)
            original = compatible_xbe(contents, expected)
            if len(contents) != executable.size or not original:
                raise ValueError("unsupported XBE revision")
            for name in ESSENTIALS:
                resource = disc.find(name.split("/"))
                if resource is None or resource.is_dir or not resource.size:
                    raise ValueError("missing " + name)
            return {"source": str(image), "layout": "iso", "xbe_sha1": expected,
                    "original_xbe_sha1": original, "warnings": warnings}
        except (OSError, ValueError) as error:
            errors.append(f"{image.name}: {error}")
        finally:
            if disc is not None:
                disc.close()
    raise ValueError("no matching local game/mission1 assets: " + "; ".join(errors or ["no supported ISO/extracted layout"]))


def create(options):
    output = options.output.absolute()
    address = ipaddress.IPv4Address(options.address)
    ipaddress.IPv4Address(options.bind)
    if address.is_unspecified or address.is_multicast or str(address) == "255.255.255.255":
        raise ValueError("--address must be a connectable numeric IPv4 address")
    if not 1 <= options.port <= 65535 or not 1 <= options.clients <= 8 or not 1 <= options.days <= 3650:
        raise ValueError("port 1..65535, clients 1..8 and certificate days 1..3650 required")
    if not re.fullmatch(r"[A-Za-z0-9](?:[A-Za-z0-9.-]{0,251}[A-Za-z0-9])?", options.hostname):
        raise ValueError("hostname must be a DNS name without whitespace or configuration delimiters")
    if len(set(options.admin_client)) != len(options.admin_client) or any(not 1 <= i <= options.clients for i in options.admin_client):
        raise ValueError("--admin-client must select distinct generated client numbers")
    binary = options.binary.resolve(strict=True)
    assets = options.assets.resolve(strict=True)
    expected = expected_revision(binary, options.expected_xbe_sha1)
    checked = preflight(binary, assets, expected)
    # mkdir is exclusive even if another setup process races us. No --force.
    output.parent.mkdir(parents=True, exist_ok=True)
    output.mkdir(mode=0o700)
    old_umask = os.umask(0o077)
    try:
        authority = output / "authority"; authority.mkdir(mode=0o700)
        ca_key, ca_cert = authority / "ca.key", authority / "ca.crt"
        command(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                 "-nodes", "-sha256", "-days", str(options.days), "-keyout", str(ca_key), "-out", str(ca_cert),
                 "-subj", "/CN=BLACK TDM local authority", "-addext", "basicConstraints=critical,CA:TRUE,pathlen:0",
                 "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-addext", "subjectKeyIdentifier=hash",
                 "-addext", "authorityKeyIdentifier=keyid:always,issuer"])

        def leaf(folder, name, purpose):
            identity = folder / "identity"; identity.mkdir(mode=0o700)
            key, cert = identity / (name + ".key"), identity / (name + ".crt")
            csr, ext = identity / "request.csr", identity / "extensions.cnf"
            write_new(ext, "basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                      f"extendedKeyUsage={purpose}\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always,issuer\n"
                      f"subjectAltName=DNS:{options.hostname},IP:{address}\n")
            command(["openssl", "req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
                     "-keyout", str(key), "-out", str(csr), "-subj", f"/CN={name}"])
            command(["openssl", "x509", "-req", "-in", str(csr), "-CA", str(ca_cert), "-CAkey", str(ca_key),
                     "-set_serial", "0x" + secrets.token_hex(16), "-days", str(options.days), "-sha256",
                     "-extfile", str(ext), "-out", str(cert)])
            command(["openssl", "verify", "-x509_strict", "-purpose", "sslserver" if purpose == "serverAuth" else "sslclient",
                     "-CAfile", str(ca_cert), str(cert)])
            key.chmod(0o600); cert.chmod(0o600)
            shutil.copyfile(ca_cert, identity / "ca.crt")
            csr.unlink(); ext.unlink()
            return key, cert

        server = output / "server"; server.mkdir(mode=0o700)
        _, server_cert = leaf(server, "server", "serverAuth")
        server_pin = fingerprint(server_cert)
        clients, admins = [], []
        for number in range(1, options.clients + 1):
            folder = output / f"client{number:02d}"; folder.mkdir(mode=0o700)
            _, certificate = leaf(folder, "client", "clientAuth")
            pin = fingerprint(certificate)
            if number in options.admin_client:
                admins.append(pin)
            write_new(folder / "client.toml", f'''config_version = 1
[server]
address = {quoted(address)}
port = {options.port}
hostname = {quoted(options.hostname)}
pin = {quoted(server_pin)}
[identity]
certificate = "identity/client.crt"
private_key = "identity/client.key"
ca = "identity/ca.crt"
''')
            clients.append({"directory": folder.name, "principal_spki_sha256": pin, "admin": number in options.admin_client})
        write_new(server / "server.toml", f'''config_version = 1
[server]
name = "BLACK TDM local"
bind = {quoted(options.bind)}
port = {options.port}
mode = "tdm"
map = 1
capacity = 8
team_capacity = 4
[identity]
certificate = "identity/server.crt"
private_key = "identity/server.key"
client_ca = "identity/ca.crt"
[admin]
keys = {json.dumps(admins)}
''')
        for folder, role in [(server, "server")] + [(output / item["directory"], "client") for item in clients]:
            args = [sys.executable, str(SCRIPT), "launch", "--role", role, "--config", str(folder / (role + ".toml")),
                    "--binary", str(binary), "--assets", str(assets), "--expected-xbe-sha1", expected]
            write_new(folder / "start.sh", "#!/bin/sh\nexec " + shlex.join(args) + ' "$@"\n', 0o700)
        write_new(output / "manifest.json", json.dumps({"scope": "local Linux provisioning; native internal protagonist retained",
            "binary": str(binary), "binary_sha256_at_setup": digest(binary), "assets": checked,
            "server_spki_sha256": server_pin, "clients": clients, "admin_principals": admins}, indent=2) + "\n")
        print(f"Created private setup: {output}\nServer: {server / 'start.sh'}")
        for item in clients:
            print(f"Client: {output / item['directory'] / 'start.sh'}" + (" [Admin configured]" if item["admin"] else ""))
    finally:
        os.umask(old_umask)


def launch(options):
    binary, assets = options.binary.resolve(strict=True), options.assets.resolve(strict=True)
    expected = expected_revision(binary, options.expected_xbe_sha1)
    checked = preflight(binary, assets, expected)
    config = options.config.resolve(strict=True)
    with config.open("rb") as source:
        contents = source.read(65537)
    if len(contents) > 65536:
        raise ValueError("config exceeds runtime's 65536-byte bound")
    parsed = tomllib.loads(contents.decode("utf-8"))
    identity = parsed.get("identity", {})
    for field in ("certificate", "private_key", "client_ca" if options.role == "server" else "ca"):
        value = identity.get(field)
        if not isinstance(value, str) or not value:
            raise ValueError("missing identity." + field)
        resource = (config.parent / value).resolve(strict=True)
        if not resource.is_file():
            raise ValueError("identity resource is not a regular file")
        if field == "private_key" and resource.stat().st_mode & 0o077:
            raise ValueError("private key permissions must deny group/other access (chmod 600)")
    if options.check_only:
        print(json.dumps({"role": options.role, "config": str(config), "assets": checked}, indent=2))
        return
    if not os.environ.get("DISPLAY") and not os.environ.get("WAYLAND_DISPLAY"):
        raise ValueError("native runtime requires graphics; use a desktop display (Xvfb is only a test environment)")
    instance = config.parent / "runtime"; instance.mkdir(mode=0o700, exist_ok=True)
    if instance.is_symlink():
        raise ValueError("runtime directory must not be a symlink")
    lock = (instance / "launch.lock").open("a")
    try:
        fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError as error:
        raise ValueError("this private instance is already running") from error
    target = instance / "BLACK"
    if target.is_symlink():
        raise ValueError("instance binary must not be a symlink")
    if not target.exists() or digest(target) != digest(binary):
        with tempfile.NamedTemporaryFile(prefix="BLACK-", dir=instance, delete=False) as temporary:
            staged = Path(temporary.name)
        try:
            # Linux reflink when supported; independent inode, no hard link to
            # a build that may later be replaced/truncated by the linker.
            command(["cp", "--reflink=auto", "--", str(binary), str(staged)])
            staged.chmod(0o700); os.replace(staged, target)
        finally:
            staged.unlink(missing_ok=True)
    linked_assets = instance / "assets"
    if linked_assets.is_symlink():
        if linked_assets.resolve() != assets:
            raise ValueError("instance assets link points elsewhere; inspect it before replacing")
    elif linked_assets.exists():
        raise ValueError("instance assets must be the provisioned link, not a copied/unknown directory")
    else:
        linked_assets.symlink_to(assets, target_is_directory=True)
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith(("BLACK_COOP_", "BLACK_PVP_", "BLACK_TDM_"))}
    # Keep the instance lock across exec. The terminal/window controls this
    # exact native process; no global pkill or unrelated process is managed.
    os.set_inheritable(lock.fileno(), True)
    print(f"Launching {options.role}; private runtime/logs: {instance}", flush=True)
    os.chdir(instance)
    os.execvpe(str(target), [str(target), "--tdm-session-" + options.role, str(config)], environment)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    for name in ("create", "check", "launch"):
        item = sub.add_parser(name)
        item.add_argument("--binary", type=Path, default=ROOT / "out/build/release/BLACK")
        item.add_argument("--assets", type=Path, default=ROOT / "assets")
        item.add_argument("--expected-xbe-sha1")
        if name == "create":
            item.add_argument("--output", type=Path, default=ROOT / "out/tdm-local")
            item.add_argument("--clients", type=int, default=2)
            item.add_argument("--admin-client", type=int, action="append", default=[])
            item.add_argument("--bind", default="127.0.0.1")
            item.add_argument("--address", default="127.0.0.1")
            item.add_argument("--hostname", default="localhost")
            item.add_argument("--port", type=int, default=1508)
            item.add_argument("--days", type=int, default=30)
        elif name == "launch":
            item.add_argument("--role", choices=("server", "client"), required=True)
            item.add_argument("--config", type=Path, required=True)
            item.add_argument("--check-only", action="store_true")
    options = parser.parse_args(argv)
    try:
        if options.action == "create":
            create(options)
        elif options.action == "launch":
            launch(options)
        else:
            print(json.dumps(preflight(options.binary, options.assets,
                                       expected_revision(options.binary.resolve(), options.expected_xbe_sha1)), indent=2))
        return 0
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, str(error) + "\n")


if __name__ == "__main__":
    main()
