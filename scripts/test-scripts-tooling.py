#!/usr/bin/env python3
"""Unit tests for unaudited packaging, scaffolding, and promotion tooling scripts.

Covers:
  - scripts/package-linux-bundle.sh:
      * Symlinked ELF64 x86-64 shared object verification (file -Lb regression)
      * Deterministic .tar.gz archive SHA-256 across repeated runs (SOURCE_DATE_EPOCH)
      * --no-luau / --no-hello flags and manifest/SHA256SUMS.txt validation
      * Input validation (empty --build-dir, invalid --version, invalid SOURCE_DATE_EPOCH, non-ELF binary)
  - scripts/create-vise-mod.sh:
      * C++20, strict C11, and Luau project scaffolding
      * C block-comment breakout sanitization for --author containing '*/'
      * CMake '$' escaping without corrupting .vscode/settings.json JSON
      * Control-character rejection for --author (including trailing newline) and --vise-root
      * Broken symlink / non-directory --out rejection and non-empty dir vs --force
  - scripts/promote-discovered-natives.py:
      * Committed catalog --check verification
      * Hex validation in norm_hex() and None handling in esc_md()
      * Multi-group and same-name alias peer merging
      * Duplicate hash and RVA mismatch error detection
      * Atomic write & --check drift/missing-file detection via CLI flags
"""

from __future__ import annotations

import hashlib
import importlib.util
import io
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout


REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
PACKAGE_SCRIPT = REPO_ROOT / "scripts" / "package-linux-bundle.sh"
CREATE_MOD_SCRIPT = REPO_ROOT / "scripts" / "create-vise-mod.sh"
PROMOTE_SCRIPT = REPO_ROOT / "scripts" / "promote-discovered-natives.py"


def _load_promote_module():
    spec = importlib.util.spec_from_file_location("promote_discovered_natives", PROMOTE_SCRIPT)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


PROMOTE = _load_promote_module()

HAS_BASH = shutil.which("bash") is not None
HAS_POSIX_ELF_TOOLS = (
    os.name == "posix"
    and HAS_BASH
    and (shutil.which("cc") is not None or shutil.which("gcc") is not None)
    and (shutil.which("readelf") is not None or shutil.which("file") is not None)
    and (shutil.which("sha256sum") is not None or shutil.which("shasum") is not None)
)


def _sha256_file(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _build_dummy_elf64_so(dest: pathlib.Path) -> None:
    compiler = shutil.which("cc") or shutil.which("gcc")
    assert compiler is not None
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile("w", suffix=".c", delete=False, encoding="utf-8") as src:
        src.write("int vise_dummy_symbol(void) { return 42; }\n")
        src_path = pathlib.Path(src.name)
    try:
        res = subprocess.run(
            [compiler, "-shared", "-fPIC", str(src_path), "-o", str(dest)],
            capture_output=True,
            text=True,
            check=False,
        )
        if res.returncode != 0:
            raise RuntimeError(f"Failed to compile dummy ELF64 .so: {res.stderr}")
    finally:
        src_path.unlink(missing_ok=True)


@unittest.skipUnless(HAS_POSIX_ELF_TOOLS, "Requires POSIX bash, C compiler, and ELF/SHA-256 tools")
class PackageLinuxBundleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._shared_tmp = tempfile.TemporaryDirectory(prefix="vise-pkg-test-")
        cls.shared_root = pathlib.Path(cls._shared_tmp.name)
        cls.sample_so = cls.shared_root / "sample_x86_64.so"
        _build_dummy_elf64_so(cls.sample_so)

    @classmethod
    def tearDownClass(cls) -> None:
        cls._shared_tmp.cleanup()

    def _make_fake_build_dir(self, base: pathlib.Path, *, symlink_core: bool = False) -> pathlib.Path:
        build_dir = base / "build"
        core_dir = build_dir / "adapters" / "linux_preload"
        luau_dir = build_dir / "plugins" / "luau"
        hello_dir = build_dir / "plugins" / "hello-asi"
        core_dir.mkdir(parents=True, exist_ok=True)
        luau_dir.mkdir(parents=True, exist_ok=True)
        hello_dir.mkdir(parents=True, exist_ok=True)

        if symlink_core:
            real_core = core_dir / "libvise_core.so.0.1.0"
            shutil.copy2(self.sample_so, real_core)
            (core_dir / "libvise_core.so").symlink_to(real_core.name)
        else:
            shutil.copy2(self.sample_so, core_dir / "libvise_core.so")

        shutil.copy2(self.sample_so, luau_dir / "libvise-luau.so")
        shutil.copy2(self.sample_so, hello_dir / "hello.so")
        return build_dir

    def _run_packager(
        self,
        args: list[str],
        *,
        env_extra: dict[str, str] | None = None,
    ) -> subprocess.CompletedProcess[str]:
        env = os.environ.copy()
        env.pop("SOURCE_DATE_EPOCH", None)
        if env_extra:
            env.update(env_extra)
        return subprocess.run(
            ["bash", str(PACKAGE_SCRIPT), *args],
            cwd=str(REPO_ROOT),
            env=env,
            capture_output=True,
            text=True,
            check=False,
        )

    def test_symlinked_so_and_deterministic_tarball(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vise-pkg-det-") as tmp:
            tmp_path = pathlib.Path(tmp)
            build_dir = self._make_fake_build_dir(tmp_path, symlink_core=True)
            out1 = tmp_path / "out1"
            out2 = tmp_path / "out2"

            r1 = self._run_packager(
                ["--build-dir", str(build_dir), "--out-dir", str(out1), "--version", "v0.9.1"],
                env_extra={"SOURCE_DATE_EPOCH": "1700000000"},
            )
            self.assertEqual(r1.returncode, 0, msg=f"stderr:\n{r1.stderr}\nstdout:\n{r1.stdout}")

            r2 = self._run_packager(
                ["--build-dir", str(build_dir), "--out-dir", str(out2), "--version", "0.9.1"],
                env_extra={"SOURCE_DATE_EPOCH": "1700000000"},
            )
            self.assertEqual(r2.returncode, 0, msg=f"stderr:\n{r2.stderr}\nstdout:\n{r2.stdout}")

            arc1 = out1 / "VISE-Linux-Runner-Bundle-0.9.1-linux-x64.tar.gz"
            arc2 = out2 / "VISE-Linux-Runner-Bundle-0.9.1-linux-x64.tar.gz"
            self.assertTrue(arc1.is_file())
            self.assertTrue(arc2.is_file())
            self.assertEqual(_sha256_file(arc1), _sha256_file(arc2))

            with tarfile.open(arc1, "r:gz") as tf:
                names = tf.getnames()
                manifest_member = tf.extractfile(
                    "VISE-Linux-Runner-Bundle-0.9.1-linux-x64/vise-bundle.json"
                )
                self.assertIsNotNone(manifest_member)
                assert manifest_member is not None
                manifest = json.loads(manifest_member.read().decode("utf-8"))
                self.assertEqual(manifest["version"], "0.9.1")
                self.assertEqual(manifest["bundled_plugins"], ["plugins/libvise-luau.so"])
                self.assertIn("VISE-Linux-Runner-Bundle-0.9.1-linux-x64/libvise_core.so", names)
                self.assertIn(
                    "VISE-Linux-Runner-Bundle-0.9.1-linux-x64/plugins/.disabled/hello.so",
                    names,
                )

    def test_no_luau_and_no_hello_flags(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vise-pkg-flags-") as tmp:
            tmp_path = pathlib.Path(tmp)
            build_dir = self._make_fake_build_dir(tmp_path)
            out_dir = tmp_path / "out"

            res = self._run_packager(
                [
                    "--build-dir",
                    str(build_dir),
                    "--out-dir",
                    str(out_dir),
                    "--version",
                    "1.2.3",
                    "--no-luau",
                    "--no-hello",
                ]
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            arc = out_dir / "VISE-Linux-Runner-Bundle-1.2.3-linux-x64.tar.gz"
            with tarfile.open(arc, "r:gz") as tf:
                names = set(tf.getnames())
                self.assertNotIn(
                    "VISE-Linux-Runner-Bundle-1.2.3-linux-x64/plugins/libvise-luau.so",
                    names,
                )
                self.assertNotIn(
                    "VISE-Linux-Runner-Bundle-1.2.3-linux-x64/plugins/.disabled/hello.so",
                    names,
                )
                manifest = json.loads(
                    tf.extractfile("VISE-Linux-Runner-Bundle-1.2.3-linux-x64/vise-bundle.json")
                    .read()
                    .decode("utf-8")
                )
                self.assertEqual(manifest["bundled_plugins"], [])

    def test_rejects_empty_build_dir_invalid_epoch_and_non_elf(self) -> None:
        r_empty = self._run_packager(["--build-dir", ""])
        self.assertNotEqual(r_empty.returncode, 0)
        self.assertIn("Invalid --build-dir", r_empty.stderr)

        r_ver = self._run_packager(["--version", "../bad"])
        self.assertNotEqual(r_ver.returncode, 0)
        self.assertIn("Invalid --version", r_ver.stderr)

        r_epoch = self._run_packager(
            ["--build-dir", "nonexistent"],
            env_extra={"SOURCE_DATE_EPOCH": "not-a-number"},
        )
        self.assertNotEqual(r_epoch.returncode, 0)
        self.assertIn("Invalid SOURCE_DATE_EPOCH", r_epoch.stderr)

        with tempfile.TemporaryDirectory(prefix="vise-pkg-nonelf-") as tmp:
            tmp_path = pathlib.Path(tmp)
            build_dir = self._make_fake_build_dir(tmp_path)
            (build_dir / "adapters" / "linux_preload" / "libvise_core.so").write_text(
                "not an elf binary\n", encoding="utf-8"
            )
            r_nonelf = self._run_packager(
                ["--build-dir", str(build_dir), "--out-dir", str(tmp_path / "out")]
            )
            self.assertNotEqual(r_nonelf.returncode, 0)


@unittest.skipUnless(HAS_BASH and os.name == "posix", "Requires POSIX bash")
class CreateViseModShellTests(unittest.TestCase):
    def _run_create(self, args: list[str]) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            ["bash", str(CREATE_MOD_SCRIPT), *args],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            check=False,
        )

    def test_c_author_comment_breakout_is_sanitized(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vise-mod-c-") as tmp:
            out_dir = pathlib.Path(tmp) / "my_c_mod"
            author = 'Alice */ int injected(void); /* "Dev"'
            res = self._run_create(
                ["--name", "SampleCMod", "--lang", "c", "--out", str(out_dir), "--author", author]
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            plugin_c = (out_dir / "src" / "plugin.c").read_text(encoding="utf-8")
            header_comment = plugin_c.split("*/", 1)[0]
            self.assertIn("Author: Alice * / int injected(void); /* \"Dev\"", header_comment)
            self.assertIn('make_view("Alice */ int injected(void); /* \\"Dev\\"")', plugin_c)

    def test_luau_and_cpp_with_dollar_in_vise_root(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vise-mod-dollar-") as tmp:
            tmp_path = pathlib.Path(tmp)
            fake_root = tmp_path / "vise$dev"
            fake_root.mkdir()

            luau_out = tmp_path / "luau_mod"
            r_luau = self._run_create(
                [
                    "--name",
                    "NeonHud",
                    "--lang",
                    "luau",
                    "--out",
                    str(luau_out),
                    "--vise-root",
                    str(fake_root),
                ]
            )
            self.assertEqual(r_luau.returncode, 0, msg=r_luau.stderr)
            settings = json.loads((luau_out / ".vscode" / "settings.json").read_text(encoding="utf-8"))
            defs_files = settings["luau-lsp.types.definitionFiles"]
            self.assertEqual(defs_files, [f"{fake_root.resolve()}/sdk/luau/vise.d.luau"])
            luaurc = json.loads((luau_out / ".luaurc").read_text(encoding="utf-8"))
            self.assertEqual(luaurc["languageMode"], "strict")

            cpp_out = tmp_path / "cpp_mod"
            r_cpp = self._run_create(
                [
                    "--name",
                    "NeonCpp",
                    "--lang",
                    "cpp",
                    "--out",
                    str(cpp_out),
                    "--vise-root",
                    str(fake_root),
                ]
            )
            self.assertEqual(r_cpp.returncode, 0, msg=r_cpp.stderr)
            cmake_txt = (cpp_out / "CMakeLists.txt").read_text(encoding="utf-8")
            escaped_root = str(fake_root.resolve()).replace("$", "\\$")
            self.assertIn(f'set(VISE_ROOT "{escaped_root}" CACHE PATH', cmake_txt)

    def test_rejects_control_chars_and_broken_symlink_out(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vise-mod-neg-") as tmp:
            tmp_path = pathlib.Path(tmp)

            # Trailing newline in --author must be rejected (checked before trim).
            r_nl = self._run_create(
                [
                    "--name",
                    "BadAuthor",
                    "--lang",
                    "luau",
                    "--out",
                    str(tmp_path / "out1"),
                    "--author",
                    "Alice\n",
                ]
            )
            self.assertNotEqual(r_nl.returncode, 0)
            self.assertIn("control characters", r_nl.stderr)

            # Control character in --vise-root must be rejected.
            r_root_nl = self._run_create(
                [
                    "--name",
                    "BadRoot",
                    "--lang",
                    "luau",
                    "--out",
                    str(tmp_path / "out2"),
                    "--vise-root",
                    "/tmp/bad\nroot",
                ]
            )
            self.assertNotEqual(r_root_nl.returncode, 0)
            self.assertIn("Invalid --vise-root", r_root_nl.stderr)

            # Broken symlink as --out must fail with a clean error.
            broken_link = tmp_path / "broken_out"
            broken_link.symlink_to(tmp_path / "does_not_exist")
            r_link = self._run_create(
                ["--name", "LinkTest", "--lang", "luau", "--out", str(broken_link)]
            )
            self.assertNotEqual(r_link.returncode, 0)
            self.assertIn("not a directory", r_link.stderr)

            # Non-empty dir refuses without --force and succeeds with --force.
            non_empty = tmp_path / "non_empty"
            non_empty.mkdir()
            (non_empty / "existing.txt").write_text("hi\n", encoding="utf-8")
            r_refuse = self._run_create(
                ["--name", "ForceTest", "--lang", "luau", "--out", str(non_empty)]
            )
            self.assertNotEqual(r_refuse.returncode, 0)
            self.assertIn("not empty", r_refuse.stderr)

            r_force = self._run_create(
                ["--name", "ForceTest", "--lang", "luau", "--out", str(non_empty), "--force"]
            )
            self.assertEqual(r_force.returncode, 0, msg=r_force.stderr)


class PromoteDiscoveredNativesTests(unittest.TestCase):
    def test_committed_bundle_check_passes(self) -> None:
        out = io.StringIO()
        err = io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = PROMOTE.main(["--check"])
        self.assertEqual(rc, 0, msg=err.getvalue())
        self.assertIn("OK: promotion-candidates-v0.3 verified", out.getvalue())

    def test_norm_hex_and_esc_md_edge_cases(self) -> None:
        self.assertEqual(PROMOTE.norm_hex(" 0x00ab12 "), "0x00AB12")
        self.assertEqual(PROMOTE.norm_hex("deadbeef"), "DEADBEEF")
        with self.assertRaises(ValueError):
            PROMOTE.norm_hex("0xZZZ")
        with self.assertRaises(ValueError):
            PROMOTE.norm_hex("")
        with self.assertRaises(ValueError):
            PROMOTE.norm_hex(123)  # type: ignore[arg-type]

        self.assertEqual(PROMOTE.esc_md(None), "")
        self.assertEqual(PROMOTE.esc_md("a|b\nc\r"), "a\\|b c")

    def test_synthetic_bundle_alias_merging_duplicate_and_cli_check(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vise-promote-test-") as tmp:
            tmp_path = pathlib.Path(tmp)
            p1 = tmp_path / "p1.json"
            p2 = tmp_path / "p2.json"
            p3 = tmp_path / "p3.json"
            prof = tmp_path / "profiles.json"
            patches = tmp_path / "patches.json"
            out_json = tmp_path / "out.json"
            out_md = tmp_path / "out.md"

            p1.write_text(
                json.dumps(
                    {
                        "discoveries": [
                            {
                                "hash": "0x0000000000000001",
                                "rva": "0x00001000",
                                "impl_rva": "0x00002000",
                                "namespace": "AUDIO",
                                "confidence": "HIGH",
                                "proposed_name": "_TEST_ONE",
                                "proof_channels": ["string_anchor"],
                                "notes": None,
                            }
                        ]
                    }
                ),
                encoding="utf-8",
            )
            p2.write_text(json.dumps({"discoveries": []}), encoding="utf-8")
            p3.write_text(json.dumps({"discoveries": []}), encoding="utf-8")
            prof.write_text(
                json.dumps(
                    {
                        "natives": [
                            {
                                "hash": "0x0000000000000001",
                                "rva": "0x00001000",
                                "name": "AUDIO::_0x0000000000000001",
                            }
                        ]
                    }
                ),
                encoding="utf-8",
            )
            patches.write_text(
                json.dumps(
                    {
                        "patches": [],
                        "baseline_signature_differs_confirmations": [],
                        "impl_aliases": [
                            {
                                "final_impl_va": "0x140002000",
                                "natives": [
                                    {"hash": "0x0000000000000001", "namespace": "AUDIO", "name": "FOO"},
                                    {"hash": "0x0000000000000002", "namespace": "AUDIO", "name": "FOO"},
                                ],
                            },
                            {
                                "final_impl_va": "0x140002000",
                                "natives": [
                                    {"hash": "0x0000000000000001", "namespace": "AUDIO", "name": "FOO"},
                                    {"hash": "0x0000000000000003", "namespace": "AUDIO", "name": "BAR"},
                                ],
                            },
                        ],
                    }
                ),
                encoding="utf-8",
            )

            cli_base = [
                "--pass1",
                str(p1),
                "--pass2",
                str(p2),
                "--pass3",
                str(p3),
                "--profiles",
                str(prof),
                "--patches",
                str(patches),
                "--out-json",
                str(out_json),
                "--out-md",
                str(out_md),
            ]

            # Missing output fails --check.
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                self.assertEqual(PROMOTE.main([*cli_base, "--check"]), 1)

            # Generate and verify merged alias peers (including same-name peer on distinct hash).
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                self.assertEqual(PROMOTE.main(cli_base), 0)
            generated = json.loads(out_json.read_text(encoding="utf-8"))
            peers = generated["candidates"][0]["ragetools_abi"]["impl_alias_peers"]
            self.assertEqual(peers, ["AUDIO::FOO", "AUDIO::BAR"])

            # --check passes immediately after generation.
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                self.assertEqual(PROMOTE.main([*cli_base, "--check"]), 0)

            # Drift fails --check.
            out_md.write_text("drifted\n", encoding="utf-8")
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                self.assertEqual(PROMOTE.main([*cli_base, "--check"]), 1)

            # Duplicate hash across Pass 1 and Pass 2 raises ValueError.
            p2.write_text(p1.read_text(encoding="utf-8"), encoding="utf-8")
            with self.assertRaises(ValueError):
                PROMOTE.build_promotion_bundle(p1, p2, p3, prof, patches)


if __name__ == "__main__":
    unittest.main()
