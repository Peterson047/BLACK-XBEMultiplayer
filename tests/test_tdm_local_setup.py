#!/usr/bin/env python3
"""Local provisioning checks; real strict TLS through MemoryBIO, no game run."""
import contextlib
import importlib.util
import io
import json
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
import tomllib
import unittest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
spec = importlib.util.spec_from_file_location("setup", ROOT / "tools/tdm_local_setup.py")
setup = importlib.util.module_from_spec(spec)
spec.loader.exec_module(setup)


class LocalSetup(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="tdm-local-setup-")
        cls.output = Path(cls.temporary.name) / "private setup with spaces"
        with contextlib.redirect_stdout(io.StringIO()):
            setup.main(["create", "--output", str(cls.output), "--clients", "2", "--admin-client", "2"])

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def test_permissions_identities_and_explicit_admin(self):
        manifest = json.loads((self.output / "manifest.json").read_text())
        self.assertEqual(len(manifest["clients"]), 2)
        first, second = manifest["clients"]
        self.assertNotEqual(first["principal_spki_sha256"], second["principal_spki_sha256"])
        self.assertFalse(first["admin"])
        self.assertTrue(second["admin"])
        server = tomllib.loads((self.output / "server/server.toml").read_text())
        self.assertEqual(server["admin"]["keys"], [second["principal_spki_sha256"]])
        for path in self.output.rglob("*"):
            if path.is_dir():
                self.assertEqual(path.stat().st_mode & 0o077, 0)
            if path.suffix == ".key":
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        client = tomllib.loads((self.output / "client01/client.toml").read_text())
        self.assertEqual(client["server"]["pin"], manifest["server_spki_sha256"])

    def test_existing_setup_never_overwritten(self):
        files = {str(path): setup.digest(path) for path in self.output.rglob("*") if path.is_file()}
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            setup.main(["create", "--output", str(self.output), "--clients", "1"])
        self.assertEqual(files, {str(path): setup.digest(path) for path in self.output.rglob("*") if path.is_file()})

    def test_strict_real_tls13_mutual_authentication(self):
        server = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        server.minimum_version = server.maximum_version = ssl.TLSVersion.TLSv1_3
        server.verify_mode = ssl.CERT_REQUIRED
        server.verify_flags |= ssl.VERIFY_X509_STRICT
        server.load_verify_locations(str(self.output / "authority/ca.crt"))
        server.load_cert_chain(str(self.output / "server/identity/server.crt"), str(self.output / "server/identity/server.key"))
        client = ssl.create_default_context(cafile=str(self.output / "client01/identity/ca.crt"))
        client.minimum_version = client.maximum_version = ssl.TLSVersion.TLSv1_3
        client.verify_flags |= ssl.VERIFY_X509_STRICT
        client.load_cert_chain(str(self.output / "client01/identity/client.crt"), str(self.output / "client01/identity/client.key"))
        ci, co, si, so = (ssl.MemoryBIO() for _ in range(4))
        c = client.wrap_bio(ci, co, server_hostname="localhost")
        s = server.wrap_bio(si, so, server_side=True)
        completed = set()
        for _ in range(20):
            for name, peer in (("client", c), ("server", s)):
                if name not in completed:
                    try:
                        peer.do_handshake()
                        completed.add(name)
                    except ssl.SSLWantReadError:
                        pass
            if co.pending:
                si.write(co.read())
            if so.pending:
                ci.write(so.read())
            if len(completed) == 2:
                break
        self.assertEqual(completed, {"client", "server"})
        self.assertEqual(c.version(), "TLSv1.3")
        self.assertIn(("DNS", "localhost"), c.getpeercert()["subjectAltName"])
        self.assertTrue(s.getpeercert(binary_form=True))
        self.assertEqual(c.write(b"strict mTLS"), 11)
        si.write(co.read())
        self.assertEqual(s.read(11), b"strict mTLS")

    def test_generated_launchers_and_asset_revision(self):
        for role, folder in (("server", "server"), ("client", "client01")):
            result = subprocess.run([str(self.output / folder / "start.sh"), "--check-only"],
                                    capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout)["role"], role)
        binary = ROOT / "out/build/release/BLACK"
        with self.assertRaises(ValueError):
            setup.preflight(binary, ROOT / "assets", "0" * 40)
        key = self.output / "client02/identity/client.key"
        key.chmod(0o644)
        try:
            result = subprocess.run([str(self.output / "client02/start.sh"), "--check-only"],
                                    capture_output=True, text=True, timeout=15)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("private key permissions", result.stderr)
        finally:
            key.chmod(0o600)


if __name__ == "__main__":
    unittest.main()
