#!/usr/bin/env python3
"""Automated unittest suite for scripts/vise-manage.py."""

from __future__ import annotations

import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from typing import Iterable, List, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
CLI_PATH = SCRIPT_DIR / "vise-manage.py"


def build_minimal_pe64(exports: Iterable[str]) -> bytes:
    """Construct a valid minimal PE32+ (x86_64) DLL with an IMAGE_EXPORT_DIRECTORY."""
    export_names = [name.encode("ascii") for name in exports]

    dos_header = bytearray(0x80)
    dos_header[0:2] = b"MZ"
    struct.pack_into("<I", dos_header, 0x3C, 0x80)  # e_lfanew = 0x80

    # Build .edata section payload at RVA 0x2000, file offset 0x200
    edata_rva = 0x2000
    edata_raw_off = 0x200

    edata = bytearray()
    if export_names:
        num = len(export_names)
        # Layout inside .edata:
        #   0x00..0x27 : IMAGE_EXPORT_DIRECTORY (40 bytes)
        #   0x28..     : AddressOfFunctions (4 * num)
        #   ...        : AddressOfNames (4 * num)
        #   ...        : AddressOfNameOrdinals (2 * num)
        #   ...        : ASCII strings (null-terminated)
        funcs_off = 40
        names_off = funcs_off + 4 * num
        ords_off = names_off + 4 * num
        strings_off = ords_off + 2 * num

        name_rvas: List[int] = []
        string_blob = bytearray()
        dll_name_rva = edata_rva + strings_off
        string_blob.extend(b"test.dll\x00")
        for nm in export_names:
            name_rvas.append(edata_rva + strings_off + len(string_blob))
            string_blob.extend(nm + b"\x00")

        edata.extend(bytearray(40))
        struct.pack_into(
            "<IIIIIIIIII",
            edata,
            0,
            0,  # Characteristics
            0,  # TimeDateStamp
            0,  # Major/MinorVersion
            dll_name_rva,  # Name
            1,  # Base
            num,  # NumberOfFunctions
            num,  # NumberOfNames
            edata_rva + funcs_off,  # AddressOfFunctions
            edata_rva + names_off,  # AddressOfNames
            edata_rva + ords_off,  # AddressOfNameOrdinals
        )
        for i in range(num):
            edata.extend(struct.pack("<I", 0x1000 + i * 16))
        for rva in name_rvas:
            edata.extend(struct.pack("<I", rva))
        for i in range(num):
            edata.extend(struct.pack("<H", i))
        edata.extend(string_blob)

    edata_virt_size = len(edata)
    edata_raw_size = ((max(len(edata), 1) + 0x1FF) // 0x200) * 0x200
    edata_padded = bytes(edata).ljust(edata_raw_size, b"\x00")

    pe_sig = b"PE\x00\x00"
    opt_size = 240  # Standard PE32+ Optional Header size (112 + 16*8)
    coff = struct.pack(
        "<HHIIIHH",
        0x8664,  # Machine: AMD64
        1,  # NumberOfSections
        0,  # TimeDateStamp
        0,  # PointerToSymbolTable
        0,  # NumberOfSymbols
        opt_size,
        0x2022,  # Characteristics: EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DLL
    )

    opt = bytearray(opt_size)
    struct.pack_into("<H", opt, 0, 0x020B)  # PE32+ Magic
    struct.pack_into("<I", opt, 56, 0x4000)  # SizeOfImage
    struct.pack_into("<I", opt, 60, 0x200)  # SizeOfHeaders
    struct.pack_into("<I", opt, 108, 16)  # NumberOfRvaAndSizes
    if export_names:
        struct.pack_into("<II", opt, 112, edata_rva, edata_virt_size)

    sec = bytearray(40)
    sec[0:6] = b".edata"
    struct.pack_into("<IIII", sec, 8, edata_virt_size, edata_rva, edata_raw_size, edata_raw_off)
    struct.pack_into("<I", sec, 36, 0x40000040)

    headers = bytes(dos_header) + pe_sig + coff + bytes(opt) + bytes(sec)
    assert len(headers) <= edata_raw_off
    return headers.ljust(edata_raw_off, b"\x00") + edata_padded


def build_minimal_elf64(exports: Iterable[str]) -> bytes:
    """Construct a valid minimal ELF64 x86-64 shared object (ET_DYN) with SHT_DYNSYM."""
    export_names = [name.encode("ascii") for name in exports]

    # Section 0: SHT_NULL
    # Section 1: SHT_STRTAB (.dynstr)
    # Section 2: SHT_DYNSYM (.dynsym)
    dynstr = bytearray(b"\x00")
    dynsym = bytearray(24)  # STN_UNDEF null symbol

    for nm in export_names:
        name_off = len(dynstr)
        dynstr.extend(nm + b"\x00")
        st_info = (1 << 4) | 2  # STB_GLOBAL | STT_FUNC
        dynsym.extend(
            struct.pack("<IBBHQQ", name_off, st_info, 0, 1, 0x1000, 16)
        )

    dynstr_off = 64
    dynsym_off = dynstr_off + len(dynstr)
    # Align to 8 bytes
    pad_len = (8 - (dynsym_off % 8)) % 8
    dynsym_off += pad_len
    shoff = dynsym_off + len(dynsym)
    sh_pad = (8 - (shoff % 8)) % 8
    shoff += sh_pad

    ehdr = bytearray(64)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 2  # ELFCLASS64
    ehdr[5] = 1  # ELFDATA2LSB
    ehdr[6] = 1  # EV_CURRENT
    struct.pack_into("<HHI", ehdr, 16, 3, 62, 1)  # ET_DYN, EM_X86_64, EV_CURRENT
    struct.pack_into("<QQQ", ehdr, 24, 0, 0, shoff)  # e_entry, e_phoff, e_shoff
    struct.pack_into("<IHHHHHH", ehdr, 48, 0, 64, 0, 0, 64, 3, 0)  # e_shnum=3, e_shentsize=64

    sh0 = bytes(64)
    sh1 = struct.pack(
        "<IIQQQQIIQQ",
        0,  # sh_name
        3,  # SHT_STRTAB
        2,  # SHF_ALLOC
        0,
        dynstr_off,
        len(dynstr),
        0,
        0,
        1,
        0,
    )
    sh2 = struct.pack(
        "<IIQQQQIIQQ",
        0,  # sh_name
        11,  # SHT_DYNSYM
        2,  # SHF_ALLOC
        0,
        dynsym_off,
        len(dynsym),
        1,  # sh_link -> section 1 (.dynstr)
        1,  # sh_info
        8,
        24,  # sh_entsize
    )

    return bytes(ehdr) + bytes(dynstr) + (b"\x00" * pad_len) + bytes(dynsym) + (b"\x00" * sh_pad) + sh0 + sh1 + sh2


def sample_profile_bytes() -> bytes:
    return (
        json.dumps(
            {
                "schema": "vise.profile.v1",
                "build": "1.0.2.1",
                "executable": "game_scarlett_master.exe",
                "pe_image_size": 184995840,
                "coff_timestamp": "0x6AF783D4",
                "hooks": {
                    "script_tick": {
                        "rva": "0x03DE2550",
                        "prologue": "41 57 41 56",
                        "patch_len": 19,
                    },
                    "script_context": {
                        "rva": "0x00A54D90",
                        "prologue": "56 48 83 EC 30",
                    },
                },
            },
            indent=2,
        )
        + "\n"
    ).encode("utf-8")


def sample_natives_bytes(count: int = 1200) -> bytes:
    natives = [
        {
            "hash": f"0x{0x1000000000000000 + i:016X}",
            "name": f"TEST::NATIVE_{i}",
            "rva": f"0x{0x04000000 + i * 16:08X}",
        }
        for i in range(count)
    ]
    return (
        json.dumps(
            {
                "schema": "vise.native_map.v1",
                "build": "1.0.2.1",
                "natives": natives,
            }
        )
        + "\n"
    ).encode("utf-8")


def run_cli(*cli_args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(CLI_PATH), *cli_args],
        capture_output=True,
        text=True,
        check=False,
    )


class ViseManageTests(unittest.TestCase):
    def _create_windows_bundle_zip(self, zip_path: Path, ini_override: str | None = None) -> None:
        prefix = "VISE-Runner-Bundle-0.1.0-windows-x64/"
        with zipfile.ZipFile(zip_path, "w") as zf:
            zf.writestr(prefix + "xinput1_4.dll", build_minimal_pe64(["XInputGetState"]))
            zf.writestr(prefix + "vise_core.dll", build_minimal_pe64(["vise_core_bootstrap"]))
            zf.writestr(
                prefix + "plugins/vise-menu.asi",
                build_minimal_pe64(["vise_plugin_init", "vise_plugin_shutdown"]),
            )
            zf.writestr(
                prefix + "plugins/vise-luau.asi",
                build_minimal_pe64(
                    ["vise_plugin_init", "vise_plugin_shutdown", "vise_luau_watch_directory"]
                ),
            )
            zf.writestr(prefix + "profiles/1.0.2.1.json", sample_profile_bytes())
            zf.writestr(prefix + "profiles/natives.1.0.2.1.json", sample_natives_bytes())
            zf.writestr(prefix + "scripts/vise_trainer.luau", b"vise.log('trainer')\n")
            if ini_override is not None:
                zf.writestr(prefix + "vise.ini", ini_override.encode("utf-8"))

    def _create_linux_bundle_tar(self, tar_path: Path) -> None:
        prefix = "VISE-Linux-Runner-Bundle-0.1.0-linux-x64/"
        files = {
            prefix + "libvise_core.so": build_minimal_elf64(["vise_core_bootstrap_utf8"]),
            prefix + "plugins/libvise-luau.so": build_minimal_elf64(
                ["vise_plugin_init", "vise_plugin_shutdown", "vise_luau_watch_directory"]
            ),
            prefix + "profiles/1.0.2.1.json": sample_profile_bytes(),
            prefix + "profiles/natives.1.0.2.1.json": sample_natives_bytes(),
            prefix + "scripts/heartbeat.luau": b"vise.log('hb')\n",
            prefix + "vise.ini": b"[vise]\ntick_hz = 60\nenable_luau_watch = true\n",
        }
        with tarfile.open(tar_path, "w:gz") as tf:
            for name, payload in files.items():
                ti = tarfile.TarInfo(name=name)
                ti.size = len(payload)
                tf.addfile(ti, io.BytesIO(payload))

    def test_install_dry_run_real_preserve_config_and_saves(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle_zip = root / "bundle.zip"
            # Intentionally put enable_overlay = true in bundle ini to verify safe default override!
            self._create_windows_bundle_zip(
                bundle_zip, ini_override="[vise]\ntick_hz = 60\nenable_overlay = true\n"
            )

            target = root / "runner"
            target.mkdir()
            # Pre-existing user save & runner files that must NEVER be touched
            save_dir = target / "data" / "7952987A"
            save_dir.mkdir(parents=True)
            save_file = save_dir / "save01.sav"
            save_payload = b"USER_SAVE_BYTES_DO_NOT_TOUCH_12345"
            save_file.write_bytes(save_payload)
            runner_cfg = target / "victory.toml"
            runner_cfg.write_text("fullscreen = false\n", encoding="utf-8")

            # 1. Dry-run must not write any files
            res = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
                "--dry-run",
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("[dry-run]", res.stdout)
            self.assertFalse((target / "vise_core.dll").exists())
            self.assertFalse((target / "vise.ini").exists())

            # 2. Real install
            res = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue((target / "xinput1_4.dll").is_file())
            self.assertTrue((target / "vise_core.dll").is_file())
            self.assertTrue((target / "plugins" / "vise-menu.asi").is_file())
            self.assertTrue((target / "plugins" / "vise-luau.asi").is_file())
            self.assertTrue((target / "profiles" / "1.0.2.1.json").is_file())
            self.assertTrue((target / "profiles" / "natives.1.0.2.1.json").is_file())
            self.assertTrue((target / "scripts" / "vise_trainer.luau").is_file())

            # Verify enable_overlay = false enforced on new install
            ini_text = (target / "vise.ini").read_text(encoding="utf-8")
            self.assertIn("enable_overlay = false", ini_text)
            self.assertNotIn("enable_overlay = true", ini_text)

            # Verify user saves & runner config untouched
            self.assertEqual(save_file.read_bytes(), save_payload)
            self.assertEqual(runner_cfg.read_text(encoding="utf-8"), "fullscreen = false\n")

            # 3. Customize vise.ini and re-run install -> must preserve vise.ini
            custom_ini = "[vise]\ntick_hz = 120\nlog_level = debug\nenable_overlay = false\n"
            (target / "vise.ini").write_text(custom_ini, encoding="utf-8")
            res2 = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
            )
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertEqual((target / "vise.ini").read_text(encoding="utf-8"), custom_ini)

            # 4. --force-config overwrites vise.ini while enforcing enable_overlay=false
            res3 = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
                "--force-config",
            )
            self.assertEqual(res3.returncode, 0, res3.stderr)
            forced_ini = (target / "vise.ini").read_text(encoding="utf-8")
            self.assertIn("tick_hz = 60", forced_ini)
            self.assertIn("enable_overlay = false", forced_ini)
            self.assertEqual(save_file.read_bytes(), save_payload)

    def test_install_linux_tar_gz_and_directory_bundle(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tar_path = root / "VISE-Linux-Runner-Bundle-0.1.0-linux-x64.tar.gz"
            self._create_linux_bundle_tar(tar_path)

            target = root / "xmem_runner"
            res = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(tar_path),
                "--platform",
                "auto",
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue((target / "libvise_core.so").is_file())
            self.assertTrue((target / "plugins" / "libvise-luau.so").is_file())
            self.assertTrue((target / "profiles" / "1.0.2.1.json").is_file())
            self.assertTrue((target / "scripts" / "heartbeat.luau").is_file())
            self.assertIn("enable_overlay = false", (target / "vise.ini").read_text(encoding="utf-8"))

            # Also verify directory bundle install
            dir_bundle = root / "dir_bundle"
            (dir_bundle / "plugins").mkdir(parents=True)
            (dir_bundle / "profiles").mkdir(parents=True)
            (dir_bundle / "libvise_core.so").write_bytes(build_minimal_elf64(["vise_core_bootstrap_utf8"]))
            (dir_bundle / "profiles" / "1.0.2.1.json").write_bytes(sample_profile_bytes())
            (dir_bundle / "profiles" / "natives.1.0.2.1.json").write_bytes(sample_natives_bytes())
            target2 = root / "xmem_runner2"
            res_dir = run_cli(
                "install",
                "--target",
                str(target2),
                "--bundle",
                str(dir_bundle),
                "--platform",
                "linux",
            )
            self.assertEqual(res_dir.returncode, 0, res_dir.stderr)
            self.assertTrue((target2 / "libvise_core.so").is_file())

    def test_install_rejects_archive_path_traversal(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            evil_zip = root / "evil.zip"
            with zipfile.ZipFile(evil_zip, "w") as zf:
                zf.writestr("../escape.dll", b"evil")
                zf.writestr("vise_core.dll", build_minimal_pe64(["vise_core_bootstrap"]))

            target = root / "runner"
            target.mkdir()
            res = run_cli("install", "--target", str(target), "--bundle", str(evil_zip))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("traversal", res.stderr.lower())
            self.assertFalse((root / "escape.dll").exists())

            evil_tar = root / "evil.tar.gz"
            with tarfile.open(evil_tar, "w:gz") as tf:
                ti = tarfile.TarInfo(name="../../escape.so")
                data = b"evil"
                ti.size = len(data)
                tf.addfile(ti, io.BytesIO(data))

            res_tar = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(evil_tar),
                "--platform",
                "linux",
            )
            self.assertNotEqual(res_tar.returncode, 0)
            self.assertIn("traversal", res_tar.stderr.lower())

    def test_doctor_healthy_windows_and_linux_json(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Windows healthy runner
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            win_dir = root / "win_runner"
            self.assertEqual(
                run_cli("install", "--target", str(win_dir), "--bundle", str(win_zip)).returncode,
                0,
            )
            (win_dir / "vise.log").write_text(
                "\n".join(
                    [
                        f"[INFO] vise_core bootstrap started; root={win_dir}",
                        "[INFO] matched target image: build='1.0.2.1' executable='game_scarlett_master.exe' base=0x00007FFB2A510000 image_size=184995840 coff_timestamp=0x6AF783D4",
                        "[INFO] live native handler verification: verified=6814, skipped=15",
                        "[INFO] live native discovery complete: named=6814, pdata_total=6805, total_registered=6814",
                        "[INFO] loaded plugin 'vise-luau.asi'",
                        "[INFO] loaded plugin 'vise-menu.asi'",
                        "[INFO] plugin directory load complete: loaded=2, failed=0",
                        f"[INFO] luau directory watch active: '{win_dir / 'scripts'}'",
                        "[INFO] script-thread inline hook installed at 0x00007FFB2E2F2550 (rva=0x03DE2550, patch_len=19)",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )

            res_win = run_cli("doctor", "--target", str(win_dir), "--json")
            self.assertEqual(res_win.returncode, 0, res_win.stdout + res_win.stderr)
            report = json.loads(res_win.stdout)
            self.assertEqual(report["schema"], "vise.doctor.v1")
            self.assertEqual(report["platform"], "windows")
            self.assertEqual(report["status"], "healthy")
            self.assertEqual(report["log"]["matched_image"]["base"], "0x00007FFB2A510000")
            self.assertEqual(report["log"]["verified_natives"], 6814)
            self.assertEqual(report["log"]["loaded_plugins"], ["vise-luau.asi", "vise-menu.asi"])
            self.assertEqual(report["log"]["script_thread_hook"]["status"], "installed")

            # Linux healthy runner
            lin_tar = root / "lin.tar.gz"
            self._create_linux_bundle_tar(lin_tar)
            lin_dir = root / "lin_runner"
            self.assertEqual(
                run_cli(
                    "install",
                    "--target",
                    str(lin_dir),
                    "--bundle",
                    str(lin_tar),
                    "--platform",
                    "linux",
                ).returncode,
                0,
            )
            (lin_dir / "vise.log").write_text(
                "\n".join(
                    [
                        f"[INFO] libvise_core.so bootstrap started; root={lin_dir}",
                        "[INFO] matched target image via /proc/self/maps: build='1.0.2.1' executable='game_scarlett_master.exe' base=0x00007F0010000000 image_size=184995840 coff_timestamp=0x6AF783D4",
                        "[INFO] live native handler verification: verified=6814, skipped=15",
                        "[INFO] loaded plugin 'libvise-luau.so'",
                        "[INFO] plugin directory load complete: loaded=1, failed=0",
                        f"[INFO] luau directory watch active: '{lin_dir / 'scripts'}'",
                        "[INFO] script-thread inline hook installed at 0x00007F0013DE2550 (rva=0x03DE2550, patch_len=19)",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            res_lin = run_cli("doctor", "--target", str(lin_dir), "--json")
            self.assertEqual(res_lin.returncode, 0, res_lin.stdout + res_lin.stderr)
            lin_report = json.loads(res_lin.stdout)
            self.assertEqual(lin_report["platform"], "linux")
            self.assertEqual(lin_report["status"], "healthy")
            self.assertEqual(lin_report["log"]["matched_image"]["base"], "0x00007F0010000000")

    def test_doctor_detects_broken_config_bad_plugin_and_log_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "broken_runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Break vise.ini
            (target / "vise.ini").write_text(
                "[vise]\ntick_hz = 999\nbogus_key = yes\nplugins_dir = ../escape\n",
                encoding="utf-8",
            )
            # Drop a plugin missing vise_plugin_init
            (target / "plugins" / "no_init.asi").write_bytes(build_minimal_pe64(["some_other_fn"]))
            # Write vise.log with warnings and errors
            (target / "vise.log").write_text(
                "\n".join(
                    [
                        "[WARN] script-thread inline hook skipped (mprotect denied)",
                        "[WARN] failed to load profile 'schema.json': unknown profile field '$schema'",
                        "[ERROR] failed to load plugin 'no_init.asi': missing vise_plugin_init",
                        "[INFO] plugin directory load complete: loaded=2, failed=1",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )

            res = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            self.assertEqual(report["status"], "unhealthy")
            self.assertFalse(report["config"]["ok"])
            self.assertGreaterEqual(len(report["config"]["errors"]), 3)
            self.assertEqual(report["log"]["script_thread_hook"]["status"], "skipped")
            self.assertEqual(len(report["log"]["errors"]), 1)
            self.assertIn("vise-manage plugins disable", report["log"]["errors"][0]["fix"])
            self.assertEqual(len(report["log"]["warnings"]), 2)
            self.assertTrue(report["log"]["warnings"][0]["fix"])
            self.assertIn("profiles/1.0.2.1.json", report["log"]["warnings"][1]["fix"])

            bad_plugin = next(p for p in report["plugins"] if p["name"] == "no_init.asi")
            self.assertTrue(bad_plugin["valid_binary"])
            self.assertFalse(bad_plugin["exports_vise_plugin_init"])

    def test_plugins_and_scripts_enable_disable_list_and_json(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Disable plugin by stem
            res_dis = run_cli("plugins", "disable", "vise-menu", "--target", str(target))
            self.assertEqual(res_dis.returncode, 0, res_dis.stderr)
            self.assertFalse((target / "plugins" / "vise-menu.asi").exists())
            self.assertTrue((target / "plugins" / ".disabled" / "vise-menu.asi").is_file())

            # List plugins --json
            res_list = run_cli("plugins", "list", "--target", str(target), "--json")
            self.assertEqual(res_list.returncode, 0, res_list.stderr)
            pdata = json.loads(res_list.stdout)
            states = {p["name"]: p["state"] for p in pdata["plugins"]}
            self.assertEqual(states["vise-menu.asi"], "disabled")
            self.assertEqual(states["vise-luau.asi"], "enabled")

            # Re-enable plugin by full name
            res_en = run_cli("plugins", "enable", "vise-menu.asi", "--target", str(target))
            self.assertEqual(res_en.returncode, 0, res_en.stderr)
            self.assertTrue((target / "plugins" / "vise-menu.asi").is_file())
            self.assertFalse((target / "plugins" / ".disabled" / "vise-menu.asi").exists())

            # Disable script by stem
            res_sdis = run_cli("scripts", "disable", "vise_trainer", "--target", str(target))
            self.assertEqual(res_sdis.returncode, 0, res_sdis.stderr)
            self.assertFalse((target / "scripts" / "vise_trainer.luau").exists())
            self.assertTrue((target / "scripts" / ".disabled" / "vise_trainer.luau").is_file())

            # List scripts --json
            res_slist = run_cli("scripts", "list", "--target", str(target), "--json")
            self.assertEqual(res_slist.returncode, 0, res_slist.stderr)
            sdata = json.loads(res_slist.stdout)
            self.assertEqual(sdata["scripts"][0]["name"], "vise_trainer.luau")
            self.assertEqual(sdata["scripts"][0]["state"], "disabled")

            # Re-enable script
            res_sen = run_cli("scripts", "enable", "vise_trainer.luau", "--target", str(target))
            self.assertEqual(res_sen.returncode, 0, res_sen.stderr)
            self.assertTrue((target / "scripts" / "vise_trainer.luau").is_file())

    def test_path_traversal_rejected_on_plugins_and_scripts(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target = root / "runner"
            (target / "plugins").mkdir(parents=True)
            (target / "scripts").mkdir(parents=True)
            (target / "vise_core.dll").write_bytes(build_minimal_pe64(["vise_core_bootstrap"]))
            (target / "vise.ini").write_text("[vise]\ntick_hz = 60\n", encoding="utf-8")

            bad_names = [
                "../vise_core.dll",
                "..\\vise_core.dll",
                "../vise.ini",
                "/etc/passwd",
                "C:\\Windows\\System32\\cmd.exe",
                "sub/mod.asi",
                "sub\\mod.luau",
                "..",
                ".disabled",
                "a..b.asi",
            ]
            for bad in bad_names:
                for cmd in ("plugins", "scripts"):
                    for action in ("disable", "enable"):
                        res = run_cli(cmd, action, bad, "--target", str(target))
                        self.assertNotEqual(
                            res.returncode,
                            0,
                            f"Expected rejection for {cmd} {action} {bad!r}",
                        )

            # Ensure critical files outside plugins/scripts were never moved
            self.assertTrue((target / "vise_core.dll").is_file())
            self.assertTrue((target / "vise.ini").is_file())

    def test_doctor_corrupted_profiles_and_bad_elf64(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            lin_tar = root / "lin.tar.gz"
            self._create_linux_bundle_tar(lin_tar)
            target = root / "lin_bad"
            self.assertEqual(
                run_cli(
                    "install",
                    "--target",
                    str(target),
                    "--bundle",
                    str(lin_tar),
                    "--platform",
                    "linux",
                ).returncode,
                0,
            )

            # Corrupt 1.0.2.1.json and remove natives catalog
            (target / "profiles" / "1.0.2.1.json").write_text("{not valid json", encoding="utf-8")
            (target / "profiles" / "natives.1.0.2.1.json").unlink()
            # Add an ELF64 plugin missing vise_plugin_init and a corrupt plugin
            (target / "plugins" / "no_init.so").write_bytes(build_minimal_elf64(["other_symbol"]))
            (target / "plugins" / "corrupt.so").write_bytes(b"NOT_AN_ELF_FILE")

            res = run_cli("doctor", "--target", str(target), "--platform", "linux", "--json")
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            self.assertEqual(report["status"], "unhealthy")
            self.assertFalse(report["profiles"]["build_profile_ok"])
            self.assertFalse(report["profiles"]["natives_catalog_ok"])

            by_name = {p["name"]: p for p in report["plugins"]}
            self.assertTrue(by_name["no_init.so"]["valid_binary"])
            self.assertFalse(by_name["no_init.so"]["exports_vise_plugin_init"])
            self.assertFalse(by_name["corrupt.so"]["valid_binary"])

    def test_new_mod_delegates_to_scaffolder(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            luau_dir = Path(tmp) / "my_luau_mod"
            res = run_cli(
                "new-mod",
                "TestCliMod",
                "--template",
                "luau",
                "--out",
                str(luau_dir),
                "--author",
                "Tester",
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertTrue((luau_dir / "test_cli_mod.luau").is_file())
            self.assertTrue((luau_dir / ".luaurc").is_file())
            self.assertTrue((luau_dir / ".vscode" / "settings.json").is_file())

            cpp_dir = Path(tmp) / "my_cpp_mod"
            res_cpp = run_cli(
                "new-mod",
                "TestCppMod",
                "--template",
                "cpp",
                "--out",
                str(cpp_dir),
                "--author",
                "Tester",
            )
            self.assertEqual(res_cpp.returncode, 0, res_cpp.stdout + res_cpp.stderr)
            self.assertTrue((cpp_dir / "CMakeLists.txt").is_file())
            self.assertTrue((cpp_dir / "src" / "plugin.cpp").is_file())

    def test_lookup_natives_vehicles_explosions_mods_radio_weapons_and_json(self) -> None:
        # 1. Native by name
        res_nat = run_cli("lookup", "PLAYER::GET_PLAYER_PED", "--kind", "native", "--json")
        self.assertEqual(res_nat.returncode, 0, res_nat.stderr)
        data_nat = json.loads(res_nat.stdout)
        self.assertEqual(data_nat["schema"], "vise.lookup.v1")
        self.assertEqual(data_nat["build"], "1.0.2.1")
        self.assertGreaterEqual(data_nat["returned"], 1)
        self.assertEqual(data_nat["results"][0]["name"], "PLAYER::GET_PLAYER_PED")
        self.assertTrue(data_nat["results"][0]["hash"].startswith("0x"))
        self.assertTrue(data_nat["results"][0]["rva"].startswith("0x"))

        # 2. Native by 64-bit hex hash (canonical + discovered unnamed native)
        res_hex = run_cli("lookup", "0x5192505EB68D5FDD", "--kind", "native", "--json")
        self.assertEqual(res_hex.returncode, 0, res_hex.stderr)
        data_hex = json.loads(res_hex.stdout)
        self.assertEqual(data_hex["results"][0]["name"], "AICOVERPOINT::TASK_ENTER_COVER")

        res_disc = run_cli("lookup", "0xF03D6B0B7AB5351B", "--kind", "native", "--json")
        self.assertEqual(res_disc.returncode, 0, res_disc.stderr)
        data_disc = json.loads(res_disc.stdout)
        self.assertEqual(data_disc["results"][0]["name"], "AUDIO::_ADD_BLACKBOARD_DATA_ARRAY")
        self.assertTrue(data_disc["results"][0].get("discovered_unnamed"))

        # 3. Vehicle lookup
        res_veh = run_cli("lookup", "bmx", "--kind", "vehicle", "--json")
        self.assertEqual(res_veh.returncode, 0, res_veh.stderr)
        data_veh = json.loads(res_veh.stdout)
        self.assertEqual(data_veh["results"][0]["kind"], "vehicle")
        self.assertEqual(data_veh["results"][0]["name"], "bmx")
        self.assertEqual(data_veh["results"][0]["mm3_lo64"], "0x70D54E4D43616BCB")
        self.assertEqual(data_veh["results"][0]["category"], "bicycles")

        # 4. Explosion tags: ROCKET=38 and FLASHBANG=53
        res_rocket = run_cli("lookup", "ROCKET", "--kind", "explosion", "--json")
        self.assertEqual(res_rocket.returncode, 0, res_rocket.stderr)
        data_rocket = json.loads(res_rocket.stdout)
        rocket_entry = next(r for r in data_rocket["results"] if r["name"] == "EXP_TAG_ROCKET")
        self.assertEqual(rocket_entry["id"], 38)

        res_flash = run_cli("lookup", "FLASHBANG", "--kind", "explosion", "--json")
        self.assertEqual(res_flash.returncode, 0, res_flash.stderr)
        data_flash = json.loads(res_flash.stdout)
        flash_entry = next(r for r in data_flash["results"] if r["name"] == "EXP_TAG_FLASHBANG")
        self.assertEqual(flash_entry["id"], 53)

        # Tabular output sanity check
        res_tbl = run_cli("lookup", "rocket", "--kind", "explosion")
        self.assertEqual(res_tbl.returncode, 0, res_tbl.stderr)
        self.assertIn("EXP_TAG_ROCKET", res_tbl.stdout)
        self.assertIn("id=38", res_tbl.stdout)

        # 5. Vehicle mod shop item + protagonist PersChar hash
        res_mod = run_cli("lookup", "NITROUS_BOOST_BASIC", "--kind", "mod", "--json")
        self.assertEqual(res_mod.returncode, 0, res_mod.stderr)
        data_mod = json.loads(res_mod.stdout)
        self.assertEqual(data_mod["results"][0]["name"], "NITROUS_BOOST_BASIC")
        self.assertEqual(data_mod["results"][0]["hash"], "0x587B20F4")
        self.assertEqual(data_mod["results"][0]["slot"], "BOOST")

        res_jason = run_cli("lookup", "jason", "--kind", "mod", "--json")
        self.assertEqual(res_jason.returncode, 0, res_jason.stderr)
        data_jason = json.loads(res_jason.stdout)
        jason_entry = next(r for r in data_jason["results"] if r["name"] == "player_jason")
        self.assertEqual(jason_entry["perschar_hash"], "0x072B3FF4")

        # 6. Radio genre, weapon, and --limit cap
        res_radio = run_cli("lookup", "Radio_Genre_All", "--kind", "radio", "--json")
        self.assertEqual(res_radio.returncode, 0, res_radio.stderr)
        self.assertEqual(json.loads(res_radio.stdout)["results"][0]["index"], 0)

        res_weap = run_cli("lookup", "WEAPON_UNARMED", "--kind", "weapon", "--json")
        self.assertEqual(res_weap.returncode, 0, res_weap.stderr)
        self.assertEqual(json.loads(res_weap.stdout)["results"][0]["hash"], "0xA2719263")

        res_lim = run_cli("lookup", "a", "--kind", "vehicle", "--limit", "3", "--json")
        self.assertEqual(res_lim.returncode, 0, res_lim.stderr)
        data_lim = json.loads(res_lim.stdout)
        self.assertEqual(data_lim["returned"], 3)
        self.assertGreater(data_lim["total_matches"], 3)

    def test_validate_forwards_max_source_bytes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            big = Path(tmp) / "big.luau"
            big.write_bytes(b"-- " + b"a" * (300 * 1024 - 3))

            res_default = run_cli("validate", str(big), "--strict", "--json")
            self.assertEqual(res_default.returncode, 1, res_default.stdout + res_default.stderr)
            self.assertIn("262144-byte", res_default.stdout)

            res_raised = run_cli(
                "validate", str(big), "--strict", "--json", "--max-source-bytes", "524288"
            )
            self.assertEqual(res_raised.returncode, 0, res_raised.stdout + res_raised.stderr)
            self.assertTrue(json.loads(res_raised.stdout)["passed"])

    def test_validate_valid_and_invalid_luau_scripts(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            good_script = root / "good_mod.luau"
            good_script.write_text(
                "\n".join(
                    [
                        "-- Valid VISE Luau script",
                        "vise.on_tick(function(_dt: number)",
                        '    if not vise.native.available() then return end',
                        '    local _ok, _h = pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32")',
                        '    local _ok2, _p = pcall(vise.native.call, "PLAYER::GET_PLAYER_PED", "i32->h", 0)',
                        "end)",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            res_ok = run_cli("validate", str(good_script), "--strict", "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            ok_data = json.loads(res_ok.stdout)
            self.assertEqual(ok_data["schema"], "vise.luau-validator.v1")
            self.assertTrue(ok_data["passed"])
            self.assertEqual(ok_data["summary"]["errors"], 0)
            self.assertEqual(ok_data["summary"]["warnings"], 0)

            bad_script = root / "bad_mod.luau"
            bad_script.write_text(
                "\n".join(
                    [
                        "-- Invalid VISE Luau script",
                        'vise.native.call("PLAYER::FAKE_NONEXISTENT_NATIVE", "->i32")',
                        'vise.native.call("0xDEADBEEF12345678", "->i32")',
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            res_bad = run_cli("validate", str(bad_script), "--json")
            self.assertEqual(res_bad.returncode, 1, res_bad.stdout + res_bad.stderr)
            bad_data = json.loads(res_bad.stdout)
            self.assertFalse(bad_data["passed"])
            self.assertGreaterEqual(bad_data["summary"]["errors"], 2)

    def test_new_mod_luau_template_passes_strict_validation_and_wave2_refs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            luau_dir = Path(tmp) / "strict_luau_mod"
            res = run_cli(
                "new-mod",
                "StrictWaveTwoMod",
                "--template",
                "luau",
                "--out",
                str(luau_dir),
                "--author",
                "Tester",
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            luau_file = luau_dir / "strict_wave_two_mod.luau"
            self.assertTrue(luau_file.is_file())
            luau_text = luau_file.read_text(encoding="utf-8")
            for token in ("vise.events", "vise.storage", "vise.input", "vise-manage lookup"):
                self.assertIn(token, luau_text)

            val = run_cli("validate", str(luau_file), "--strict", "--json")
            self.assertEqual(val.returncode, 0, val.stdout + val.stderr)
            val_data = json.loads(val.stdout)
            self.assertTrue(val_data["passed"])
            self.assertEqual(val_data["summary"]["errors"], 0)
            self.assertEqual(val_data["summary"]["warnings"], 0)

            cpp_dir = Path(tmp) / "wave2_cpp_mod"
            res_cpp = run_cli(
                "new-mod",
                "WaveTwoCppMod",
                "--template",
                "cpp",
                "--out",
                str(cpp_dir),
                "--author",
                "Tester",
            )
            self.assertEqual(res_cpp.returncode, 0, res_cpp.stdout + res_cpp.stderr)
            cpp_text = (cpp_dir / "src" / "plugin.cpp").read_text(encoding="utf-8")
            for helper in (
                "vise::game::Protagonist",
                "vise::game::Vehicle",
                "vise::game::Fire",
                "vise::game::Audio",
                "vise::game::Object",
            ):
                self.assertIn(helper, cpp_text)


    def test_install_case_insensitive_vise_ini_cannot_bypass_safety_or_preserve(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle_zip = root / "upper_ini.zip"
            prefix = "VISE-Runner-Bundle-0.1.0-windows-x64/"
            with zipfile.ZipFile(bundle_zip, "w") as zf:
                zf.writestr(prefix + "xinput1_4.dll", build_minimal_pe64(["XInputGetState"]))
                zf.writestr(prefix + "vise_core.dll", build_minimal_pe64(["vise_core_bootstrap"]))
                zf.writestr(prefix + "profiles/1.0.2.1.json", sample_profile_bytes())
                zf.writestr(prefix + "profiles/natives.1.0.2.1.json", sample_natives_bytes())
                zf.writestr(prefix + "VISE.ini", b"[vise]\ntick_hz = 60\nenable_overlay = true\n")

            target = root / "runner"
            res = run_cli(
                "install", "--target", str(target), "--bundle", str(bundle_zip), "--platform", "windows"
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue((target / "vise.ini").is_file())
            self.assertNotIn("VISE.ini", {p.name for p in target.iterdir()})
            ini_text = (target / "vise.ini").read_text(encoding="utf-8")
            self.assertIn("enable_overlay = false", ini_text)
            self.assertNotIn("enable_overlay = true", ini_text)

            # Customize vise.ini and re-install without --force-config -> preserved
            custom_ini = "[vise]\ntick_hz = 120\nenable_overlay = false\n"
            (target / "vise.ini").write_text(custom_ini, encoding="utf-8")
            res2 = run_cli(
                "install", "--target", str(target), "--bundle", str(bundle_zip), "--platform", "windows"
            )
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertEqual((target / "vise.ini").read_text(encoding="utf-8"), custom_ini)
            self.assertNotIn("VISE.ini", {p.name for p in target.iterdir()})

            # Re-install with --force-config -> overwritten with safe default
            res3 = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
                "--force-config",
            )
            self.assertEqual(res3.returncode, 0, res3.stderr)
            forced_ini = (target / "vise.ini").read_text(encoding="utf-8")
            self.assertIn("tick_hz = 60", forced_ini)
            self.assertIn("enable_overlay = false", forced_ini)

    def test_lookup_protagonist_and_landmark_kinds(self) -> None:
        res_prot = run_cli("lookup", "jason", "--kind", "protagonist", "--json")
        self.assertEqual(res_prot.returncode, 0, res_prot.stderr)
        data_prot = json.loads(res_prot.stdout)
        self.assertEqual(data_prot["kind"], "protagonist")
        self.assertGreaterEqual(data_prot["returned"], 1)
        self.assertTrue(all(r["kind"] == "protagonist" for r in data_prot["results"]))
        jason = next(r for r in data_prot["results"] if r["name"] == "player_jason")
        self.assertEqual(jason["perschar_hash"], "0x072B3FF4")

        res_lm = run_cli("lookup", "leonida", "--kind", "landmark", "--json")
        self.assertEqual(res_lm.returncode, 0, res_lm.stderr)
        data_lm = json.loads(res_lm.stdout)
        self.assertEqual(data_lm["kind"], "landmark")
        self.assertGreaterEqual(data_lm["returned"], 1)
        self.assertTrue(all(r["kind"] == "landmark" for r in data_lm["results"]))

    def test_json_cli_error_outputs_json_and_exits_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            missing_dir = Path(tmp) / "does_not_exist"
            res = run_cli("doctor", "--target", str(missing_dir), "--json")
            self.assertEqual(res.returncode, 2)
            self.assertEqual(res.stderr, "")
            payload = json.loads(res.stdout)
            self.assertEqual(set(payload.keys()), {"error"})
            self.assertIn("does not exist", payload["error"])

            res_lookup = run_cli("lookup", "   ", "--json")
            self.assertEqual(res_lookup.returncode, 2)
            self.assertEqual(res_lookup.stderr, "")
            lookup_err = json.loads(res_lookup.stdout)
            self.assertIn("empty", lookup_err["error"].lower())

            res_plain = run_cli("doctor", "--target", str(missing_dir))
            self.assertEqual(res_plain.returncode, 2)
            self.assertIn("Error:", res_plain.stderr)

    def test_doctor_manifest_sha256_and_scripts_directory_limit(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Clean install: manifest matches all files
            res_ok = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            rep_ok = json.loads(res_ok.stdout)
            self.assertTrue(rep_ok["manifest"]["present"])
            self.assertGreater(rep_ok["manifest"]["checked"], 0)
            self.assertEqual(rep_ok["manifest"]["modified"], [])
            self.assertEqual(rep_ok["manifest"]["missing"], [])
            self.assertTrue(
                any(c["id"] == "manifest.integrity" and c["status"] == "ok" for c in rep_ok["checks"])
            )

            # Modify one installed file, delete another, and exceed 64 entries in scripts/
            (target / "scripts" / "vise_trainer.luau").write_text("-- modified\n", encoding="utf-8")
            (target / "plugins" / "vise-menu.asi").unlink()
            for idx in range(65):
                (target / "scripts" / f"extra_{idx:02d}.txt").write_text("x", encoding="utf-8")

            res_warn = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_warn.returncode, 0, res_warn.stdout + res_warn.stderr)
            rep_warn = json.loads(res_warn.stdout)
            self.assertIn("scripts/vise_trainer.luau", rep_warn["manifest"]["modified"])
            self.assertIn("plugins/vise-menu.asi", rep_warn["manifest"]["missing"])
            checks_by_id = {c["id"]: c for c in rep_warn["checks"]}
            self.assertEqual(checks_by_id["manifest.modified"]["status"], "warn")
            self.assertEqual(checks_by_id["manifest.missing"]["status"], "warn")
            self.assertEqual(checks_by_id["scripts.directory_limit"]["status"], "warn")
            self.assertIn("64", checks_by_id["scripts.directory_limit"]["message"])

    def test_toggle_item_already_enabled_and_already_disabled_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Enabling an already-enabled plugin reports already enabled
            res_pen = run_cli("plugins", "enable", "vise-menu", "--target", str(target))
            self.assertEqual(res_pen.returncode, 2)
            self.assertIn("already enabled", res_pen.stderr.lower())

            res_pen_json = run_cli("plugins", "enable", "vise-menu", "--target", str(target), "--json")
            self.assertEqual(res_pen_json.returncode, 2)
            self.assertIn("already enabled", json.loads(res_pen_json.stdout)["error"].lower())

            # Disabling twice reports already disabled on the second call
            self.assertEqual(
                run_cli("plugins", "disable", "vise-menu", "--target", str(target)).returncode, 0
            )
            res_pdis2 = run_cli("plugins", "disable", "vise-menu", "--target", str(target))
            self.assertEqual(res_pdis2.returncode, 2)
            self.assertIn("already disabled", res_pdis2.stderr.lower())

            # Same for scripts
            res_sen = run_cli("scripts", "enable", "vise_trainer", "--target", str(target))
            self.assertEqual(res_sen.returncode, 2)
            self.assertIn("already enabled", res_sen.stderr.lower())

            self.assertEqual(
                run_cli("scripts", "disable", "vise_trainer", "--target", str(target)).returncode, 0
            )
            res_sdis2 = run_cli("scripts", "disable", "vise_trainer", "--target", str(target))
            self.assertEqual(res_sdis2.returncode, 2)
            self.assertIn("already disabled", res_sdis2.stderr.lower())

    def test_new_mod_with_vscode_installs_modder_kit(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            mod_dir = Path(tmp) / "vscode_kit_mod"
            res = run_cli(
                "new-mod",
                "VsCodeKitMod",
                "--template",
                "luau",
                "--out",
                str(mod_dir),
                "--author",
                "Tester",
                "--with-vscode",
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            vscode_dir = mod_dir / ".vscode"
            self.assertTrue(vscode_dir.is_dir())

            tasks_path = vscode_dir / "tasks.json"
            schema_path = vscode_dir / "vise.ini.schema.json"
            luau_snip = vscode_dir / "vise-luau.code-snippets"
            cpp_snip = vscode_dir / "vise-cpp.code-snippets"
            settings_path = vscode_dir / "settings.json"

            for path in (tasks_path, schema_path, luau_snip, cpp_snip, settings_path):
                self.assertTrue(path.is_file(), f"Missing VS Code kit file: {path}")

            tasks_doc = json.loads(tasks_path.read_text(encoding="utf-8"))
            self.assertEqual(tasks_doc.get("version"), "2.0.0")
            labels = [t.get("label", "") for t in tasks_doc.get("tasks", [])]
            self.assertTrue(any("Validate" in lbl for lbl in labels), labels)
            self.assertTrue(any("Offline Luau Demo" in lbl for lbl in labels), labels)

            schema_doc = json.loads(schema_path.read_text(encoding="utf-8"))
            vise_props = schema_doc["properties"]["vise"]["properties"]
            for key in ("tick_hz", "max_scripts", "max_source_bytes", "max_storage_bytes"):
                self.assertIn(key, vise_props)

            luau_snips = json.loads(luau_snip.read_text(encoding="utf-8"))
            all_prefixes = {
                p
                for entry in luau_snips.values()
                for p in (entry.get("prefix") if isinstance(entry.get("prefix"), list) else [entry.get("prefix")])
            }
            for expected_prefix in (
                "vise-math-helpers",
                "vise-menu-bridge",
                "vise-storage-config",
                "vise-native-buf",
            ):
                self.assertIn(expected_prefix, all_prefixes)

            # Standalone mod tasks.json must use --watch (not --scripts-dir) and resolve VISE root paths.
            demo_tasks = [t for t in tasks_doc.get("tasks", []) if "Offline Luau Demo" in t.get("label", "")]
            self.assertEqual(len(demo_tasks), 1)
            self.assertIn("--watch", demo_tasks[0].get("args", []))
            self.assertNotIn("--scripts-dir", demo_tasks[0].get("args", []))
            self.assertIn("${workspaceFolder}", demo_tasks[0].get("args", []))

            val_tasks = [t for t in tasks_doc.get("tasks", []) if "Validate" in t.get("label", "")]
            self.assertEqual(len(val_tasks), 1)
            self.assertTrue(val_tasks[0]["args"][0].endswith("/scripts/vise-manage.py"))
            self.assertFalse(val_tasks[0]["args"][0].startswith("${workspaceFolder}"))

            # Scaffolded .vscode/settings.json must match sdk/vscode/settings.recommended.json keys.
            rec_settings = json.loads((Path(__file__).resolve().parent.parent / "sdk" / "vscode" / "settings.recommended.json").read_text(encoding="utf-8"))
            mod_settings = json.loads(settings_path.read_text(encoding="utf-8"))
            self.assertEqual(set(mod_settings.keys()), set(rec_settings.keys()))

            # C++ mod with --with-vscode must also resolve vise.d.luau to the VISE root.
            cpp_mod_dir = Path(tmp) / "vscode_kit_cpp_mod"
            res_cpp = run_cli(
                "new-mod",
                "VsCodeCppMod",
                "--template",
                "cpp",
                "--out",
                str(cpp_mod_dir),
                "--with-vscode",
            )
            self.assertEqual(res_cpp.returncode, 0, res_cpp.stdout + res_cpp.stderr)
            cpp_settings = json.loads((cpp_mod_dir / ".vscode" / "settings.json").read_text(encoding="utf-8"))
            self.assertTrue(
                cpp_settings["luau-lsp.types.definitionFiles"][0].endswith("/sdk/luau/vise.d.luau")
            )
            self.assertNotEqual(cpp_settings["luau-lsp.types.definitionFiles"][0], "sdk/luau/vise.d.luau")

    def test_vise_ini_luau_limits_validation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Valid configurable Luau limits pass doctor cleanly.
            (target / "vise.ini").write_text(
                "[vise]\n"
                "tick_hz = 60\n"
                "enable_luau_watch = true\n"
                "enable_overlay = false\n"
                "max_scripts = 16\n"
                "max_source_bytes = 131072\n"
                "max_storage_bytes = 262144\n",
                encoding="utf-8",
            )
            res_ok = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            doc_ok = json.loads(res_ok.stdout)
            checks_ok = {c["id"]: c for c in doc_ok["checks"]}
            self.assertEqual(checks_ok["config.vise_ini"]["status"], "ok")

            # Out-of-range limit fails doctor config check and emits clamping warning.
            (target / "vise.ini").write_text(
                "[vise]\nmax_scripts = 999\n",
                encoding="utf-8",
            )
            res_bad = run_cli("doctor", "--target", str(target), "--json")
            self.assertNotEqual(res_bad.returncode, 0)
            doc_bad = json.loads(res_bad.stdout)
            checks_bad = {c["id"]: c for c in doc_bad["checks"]}
            self.assertEqual(checks_bad["config.vise_ini"]["status"], "error")
            self.assertEqual(checks_bad["config.luau_limit_clamped.max_scripts"]["status"], "warn")
            self.assertIn("clamped to 64", checks_bad["config.luau_limit_clamped.max_scripts"]["message"])

    def test_doctor_warns_when_the_game_watchdog_is_stopped(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            (target / "vise.ini").write_text(
                "[vise]\nstop_game_watchdog = true\n", encoding="utf-8"
            )
            report = json.loads(run_cli("doctor", "--target", str(target), "--json").stdout)
            checks = {c["id"]: c for c in report["checks"]}
            self.assertEqual(checks["config.game_watchdog_stopped"]["status"], "warn")
            self.assertEqual(checks["config.vise_ini"]["status"], "ok")

            (target / "vise.ini").write_text(
                "[vise]\nstop_game_watchdog = maybe\n", encoding="utf-8"
            )
            report = json.loads(run_cli("doctor", "--target", str(target), "--json").stdout)
            messages = [c["message"] for c in report["checks"] if c["id"] == "config.vise_ini"]
            self.assertTrue(
                any(
                    "stop_game_watchdog" in m and "must be true, false, 1, or 0" in m
                    for m in messages
                )
            )

            (target / "vise.ini").write_text("[vise]\nstop_game_watchdog = 0\n", encoding="utf-8")
            report = json.loads(run_cli("doctor", "--target", str(target), "--json").stdout)
            checks = {c["id"]: c for c in report["checks"]}
            self.assertNotIn("config.game_watchdog_stopped", checks)

    def test_doctor_warns_on_clamped_vise_ini_luau_limits(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Configure all three Luau limits outside vise-luau clamp bounds.
            (target / "vise.ini").write_text(
                "[vise]\n"
                "max_scripts = 128\n"
                "max_source_bytes = 1024\n"
                "max_storage_bytes = 2097152\n",
                encoding="utf-8",
            )
            res = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            checks = {c["id"]: c for c in report["checks"]}
            self.assertEqual(checks["config.luau_limit_clamped.max_scripts"]["status"], "warn")
            self.assertIn("64", checks["config.luau_limit_clamped.max_scripts"]["message"])
            self.assertEqual(checks["config.luau_limit_clamped.max_source_bytes"]["status"], "warn")
            self.assertIn("4096", checks["config.luau_limit_clamped.max_source_bytes"]["message"])
            self.assertEqual(checks["config.luau_limit_clamped.max_storage_bytes"]["status"], "warn")
            self.assertIn("1048576", checks["config.luau_limit_clamped.max_storage_bytes"]["message"])

            clamped = {item["key"]: item for item in report["config"]["clamped_limits"]}
            self.assertEqual(clamped["max_scripts"]["clamped"], 64)
            self.assertEqual(clamped["max_source_bytes"]["clamped"], 4096)
            self.assertEqual(clamped["max_storage_bytes"]["clamped"], 1048576)

    def test_doctor_checks_scripts_lib_modules_sizes_syntax_and_safety(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            lib_dir = target / "scripts" / "lib"
            (lib_dir / "util").mkdir(parents=True)
            (lib_dir / "math_helpers.luau").write_text(
                "local M = {}\nfunction M.clamp(v: number, lo: number, hi: number): number\n"
                "    return if v < lo then lo elseif v > hi then hi else v\n"
                "end\nreturn M\n",
                encoding="utf-8",
            )
            (lib_dir / "util" / "vec.luau").write_text(
                "local V = {}\nfunction V.len(x: number, y: number): number return math.sqrt(x*x + y*y) end\nreturn V\n",
                encoding="utf-8",
            )

            # Clean shared modules pass doctor cleanly.
            res_ok = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            rep_ok = json.loads(res_ok.stdout)
            self.assertEqual(rep_ok["status"], "healthy")
            self.assertEqual(rep_ok["lib_dir"]["count"], 2)
            self.assertEqual(len(rep_ok["lib_modules"]), 2)
            self.assertTrue(all(m["syntax_ok"] and not m["over_size_limit"] for m in rep_ok["lib_modules"]))
            checks_ok = {c["id"]: c for c in rep_ok["checks"]}
            self.assertEqual(checks_ok["scripts.lib_modules"]["status"], "ok")

            # Enforce configured max_source_bytes from vise.ini against scripts/lib/*.luau.
            (target / "vise.ini").write_text(
                "[vise]\n"
                "tick_hz = 60\n"
                "enable_luau_watch = true\n"
                "enable_overlay = false\n"
                "max_source_bytes = 4096\n",
                encoding="utf-8",
            )
            (lib_dir / "oversized.luau").write_text(
                "local Big = {}\n-- " + ("A" * 4500) + "\nreturn Big\n",
                encoding="utf-8",
            )
            (lib_dir / "unsafe_mod.luau").write_text(
                'local _ = require("../escape")\nlocal _x = os.execute\n',
                encoding="utf-8",
            )

            res_warn = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_warn.returncode, 0, res_warn.stdout + res_warn.stderr)
            rep_warn = json.loads(res_warn.stdout)
            checks_warn = {c["id"]: c for c in rep_warn["checks"]}
            self.assertEqual(checks_warn["lib_module.oversized.size"]["status"], "warn")
            self.assertIn("4096", checks_warn["lib_module.oversized.size"]["message"])
            self.assertEqual(checks_warn["lib_module.unsafe_mod.safety"]["status"], "warn")

            # Raising max_source_bytes clears the oversized warning.
            (target / "vise.ini").write_text(
                "[vise]\n"
                "tick_hz = 60\n"
                "enable_luau_watch = true\n"
                "enable_overlay = false\n"
                "max_source_bytes = 16384\n",
                encoding="utf-8",
            )
            res_raised = run_cli("doctor", "--target", str(target), "--json")
            rep_raised = json.loads(res_raised.stdout)
            checks_raised = {c["id"]: c for c in rep_raised["checks"]}
            self.assertNotIn("lib_module.oversized.size", checks_raised)

            # Syntax error in a shared module fails doctor with error status (rc=1).
            (lib_dir / "broken_syntax.luau").write_text(
                "local B = {\nfunction B.bad(a, b\n    return a + b\nend\nreturn B\n",
                encoding="utf-8",
            )
            res_err = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_err.returncode, 1)
            rep_err = json.loads(res_err.stdout)
            self.assertEqual(rep_err["status"], "unhealthy")
            checks_err = {c["id"]: c for c in rep_err["checks"]}
            self.assertEqual(checks_err["lib_module.broken_syntax.syntax"]["status"], "error")

    def test_diff_subcommand_markdown_json_and_fail_on_breaking(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            old_nat = root / "natives_old.json"
            new_nat_ok = root / "natives_new_ok.json"
            new_nat_break = root / "natives_new_break.json"

            old_nat.write_text(
                json.dumps(
                    {
                        "schema": "vise.native_map.v1",
                        "build": "1.0.2.1",
                        "natives": [
                            {"hash": "0x0000000000000001", "name": "PLAYER::GET_PLAYER_PED", "rva": "0x01000000"},
                            {"hash": "0x0000000000000002", "name": "CLOCK::GET_CLOCK_HOURS", "rva": "0x01000100"},
                        ],
                    }
                ),
                encoding="utf-8",
            )
            # Non-breaking: RVA shift + newly added native
            new_nat_ok.write_text(
                json.dumps(
                    {
                        "schema": "vise.native_map.v1",
                        "build": "1.0.3.0",
                        "natives": [
                            {"hash": "0x0000000000000001", "name": "PLAYER::GET_PLAYER_PED", "rva": "0x01000200"},
                            {"hash": "0x0000000000000002", "name": "CLOCK::GET_CLOCK_HOURS", "rva": "0x01000300"},
                            {"hash": "0x0000000000000003", "name": "CLOCK::GET_CLOCK_MINUTES", "rva": "0x01000400"},
                        ],
                    }
                ),
                encoding="utf-8",
            )
            # Breaking: removed CLOCK::GET_CLOCK_HOURS
            new_nat_break.write_text(
                json.dumps(
                    {
                        "schema": "vise.native_map.v1",
                        "build": "1.0.3.0",
                        "natives": [
                            {"hash": "0x0000000000000001", "name": "PLAYER::GET_PLAYER_PED", "rva": "0x01000200"},
                        ],
                    }
                ),
                encoding="utf-8",
            )

            # 1. Non-breaking diff with --json and --fail-on-breaking -> exit 0
            res_ok = run_cli("diff", str(old_nat), str(new_nat_ok), "--json", "--fail-on-breaking")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            ok_rep = json.loads(res_ok.stdout)
            self.assertEqual(ok_rep["schema"], "vise.profile_diff.v1")
            self.assertEqual(ok_rep["summary"]["added"], 1)
            self.assertEqual(ok_rep["summary"]["rva_shifted"], 2)
            self.assertEqual(ok_rep["summary"]["breaking_changes"], 0)

            # 2. Markdown output + --markdown-out / --json-out
            md_out = root / "diff.md"
            js_out = root / "diff.json"
            res_md = run_cli(
                "diff",
                str(old_nat),
                str(new_nat_ok),
                "--markdown-out",
                str(md_out),
                "--json-out",
                str(js_out),
            )
            self.assertEqual(res_md.returncode, 0, res_md.stdout + res_md.stderr)
            self.assertIn("# VISE Profile Diff Report", res_md.stdout)
            self.assertTrue(md_out.is_file())
            self.assertTrue(js_out.is_file())

            # 3. Breaking diff without --fail-on-breaking -> exit 0; with --fail-on-breaking -> exit 2
            res_brk_soft = run_cli("diff", str(old_nat), str(new_nat_break), "--json")
            self.assertEqual(res_brk_soft.returncode, 0, res_brk_soft.stdout + res_brk_soft.stderr)
            brk_rep = json.loads(res_brk_soft.stdout)
            self.assertEqual(brk_rep["summary"]["removed"], 1)
            self.assertEqual(brk_rep["summary"]["breaking_changes"], 1)

            res_brk_hard = run_cli(
                "diff", str(old_nat), str(new_nat_break), "--json", "--fail-on-breaking"
            )
            self.assertEqual(res_brk_hard.returncode, 2)
            self.assertEqual(json.loads(res_brk_hard.stdout)["summary"]["breaking_changes"], 1)

            # 4. Build profile diff with prologue change -> breaking (exit 2)
            old_prof = root / "p1.json"
            new_prof = root / "p2.json"
            old_prof.write_bytes(sample_profile_bytes())
            p2 = json.loads(sample_profile_bytes().decode("utf-8"))
            p2["build"] = "1.0.3.0"
            p2["hooks"]["script_tick"]["prologue"] = "48 89 5C 24"
            new_prof.write_text(json.dumps(p2), encoding="utf-8")

            res_pdiff = run_cli("diff", str(old_prof), str(new_prof), "--json", "--fail-on-breaking")
            self.assertEqual(res_pdiff.returncode, 2)
            pdiff_rep = json.loads(res_pdiff.stdout)
            self.assertEqual(pdiff_rep["profile_kind"], "vise.profile.v1")
            self.assertGreaterEqual(pdiff_rep["summary"]["breaking_changes"], 1)

            # 5. Missing file and mismatched schema return JSON error cleanly with --json
            res_missing = run_cli("diff", str(root / "nope.json"), str(old_nat), "--json")
            self.assertEqual(res_missing.returncode, 2)
            self.assertIn("not found", json.loads(res_missing.stdout)["error"].lower())

            res_mismatch = run_cli("diff", str(old_nat), str(old_prof), "--json")
            self.assertEqual(res_mismatch.returncode, 1)
            self.assertIn("mismatched", json.loads(res_mismatch.stdout)["error"].lower())

    def _create_full_wave3_runner(self, runner_dir: Path) -> None:
        """Populate a healthy Windows runner folder with bundle metadata, plugins, mods, and scripts."""
        runner_dir.mkdir(parents=True, exist_ok=True)
        (runner_dir / "larp.exe").write_bytes(build_minimal_pe64([]))
        (runner_dir / "xinput1_4.dll").write_bytes(build_minimal_pe64(["XInputGetState"]))
        (runner_dir / "vise_core.dll").write_bytes(build_minimal_pe64(["vise_core_bootstrap"]))
        (runner_dir / "vise-bundle.json").write_text(
            json.dumps(
                {
                    "schema": "vise.bundle_manifest.v1",
                    "version": "0.3.1",
                    "platform": "windows-x64",
                    "target_build": "1.0.2.1",
                    "abi": "1.1",
                    "entry_proxy": "xinput1_4.dll",
                    "core_library": "vise_core.dll",
                    "bundled_plugins": [
                        "plugins/vise-luau.asi",
                        "plugins/vise-menu.asi",
                        "plugins/vise-mnk.asi",
                        "plugins/vise-vfs.asi",
                    ],
                    "preserved_user_files": [
                        "vise.ini",
                        "plugins/vise-menu-settings.json",
                        "plugins/vise-mnk.ini",
                    ],
                },
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )
        (runner_dir / "vise.ini").write_text(
            "[vise]\ntick_hz = 60\nlog_level = info\nenable_luau_watch = true\nenable_overlay = false\n",
            encoding="utf-8",
        )
        (runner_dir / "profiles").mkdir(parents=True, exist_ok=True)
        (runner_dir / "profiles" / "1.0.2.1.json").write_bytes(sample_profile_bytes())
        (runner_dir / "profiles" / "natives.1.0.2.1.json").write_bytes(sample_natives_bytes())

        plugins_dir = runner_dir / "plugins"
        plugins_dir.mkdir(parents=True, exist_ok=True)
        for pname in ("vise-menu.asi", "vise-vfs.asi", "vise-mnk.asi"):
            (plugins_dir / pname).write_bytes(
                build_minimal_pe64(["vise_plugin_init", "vise_plugin_shutdown"])
            )
        (plugins_dir / "vise-luau.asi").write_bytes(
            build_minimal_pe64(
                ["vise_plugin_init", "vise_plugin_shutdown", "vise_luau_watch_directory"]
            )
        )

        scripts_dir = runner_dir / "scripts"
        scripts_dir.mkdir(parents=True, exist_ok=True)
        (scripts_dir / "vise_trainer.luau").write_text("vise.log('ok')\n", encoding="utf-8")

        (runner_dir / "mods" / "common" / "data").mkdir(parents=True, exist_ok=True)
        (runner_dir / "mods" / "common" / "data" / "handling.meta").write_text(
            "<CHandlingDataMgr/>\n", encoding="utf-8"
        )
        (runner_dir / "mods" / "stream").mkdir(parents=True, exist_ok=True)
        (runner_dir / "mods" / "stream" / "adder.zdr").write_bytes(b"RSC8" + b"\x00" * 28)

    def test_doctor_wave3_healthy_disabled_missing_core_redirect_and_log_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # 1. bin/ auto-redirect: <launcher_root>/bin/larp.exe exists while <launcher_root>/larp.exe does not
            launcher_root = root / "CNF-Larp"
            bin_dir = launcher_root / "bin"
            self._create_full_wave3_runner(bin_dir)

            res_ok = run_cli("doctor", str(launcher_root), "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            rep_ok = json.loads(res_ok.stdout)
            self.assertEqual(rep_ok["schema"], "vise.doctor.v1")
            self.assertEqual(rep_ok["status"], "healthy")
            self.assertTrue(rep_ok["redirected"])
            self.assertEqual(Path(rep_ok["target"]).resolve(), bin_dir.resolve())
            self.assertEqual(rep_ok["runner"]["executables"], ["larp.exe"])
            self.assertTrue(rep_ok["runner"]["present"])
            self.assertEqual(rep_ok["proxy_state"], "active")
            self.assertTrue(rep_ok["bundle"]["present"])
            self.assertTrue(rep_ok["bundle"]["valid"])
            self.assertEqual(rep_ok["bundle"]["version"], "0.3.1")
            self.assertEqual(rep_ok["bundle"]["target_build"], "1.0.2.1")
            self.assertEqual(rep_ok["bundle"]["abi"], "1.1")
            self.assertEqual(rep_ok["mods"]["layer1_count"], 1)
            self.assertEqual(rep_ok["mods"]["layer2_count"], 1)
            self.assertEqual(rep_ok["mods"]["layer2_rsc8_valid"], 1)
            self.assertEqual(rep_ok["mods"]["layer2_non_rsc8"], 0)
            self.assertEqual(len(rep_ok["plugins"]), 4)
            self.assertEqual(len(rep_ok["scripts"]), 1)

            # Plain text output smoke check
            res_txt = run_cli("doctor", str(launcher_root))
            self.assertEqual(res_txt.returncode, 0, res_txt.stdout + res_txt.stderr)
            self.assertIn("Auto-redirected", res_txt.stdout)
            self.assertIn("vise-bundle.json valid", res_txt.stdout)
            self.assertIn("1 Layer 1 override(s), 1 Layer 2 stream asset(s)", res_txt.stdout)

            # 2. Disabled proxy (xinput1_4.dll.off) -> warning (exit 0, proxy_state=disabled)
            (bin_dir / "xinput1_4.dll").rename(bin_dir / "xinput1_4.dll.off")
            res_off = run_cli("doctor", str(launcher_root), "--json")
            self.assertEqual(res_off.returncode, 0, res_off.stdout + res_off.stderr)
            rep_off = json.loads(res_off.stdout)
            self.assertEqual(rep_off["status"], "warnings")
            self.assertEqual(rep_off["proxy_state"], "disabled")
            self.assertTrue(rep_off["runtime_binaries"]["xinput1_4.dll"]["disabled"])
            checks_off = {c["id"]: c for c in rep_off["checks"]}
            self.assertEqual(checks_off["core.xinput_proxy"]["status"], "warn")
            self.assertIn("disabled", checks_off["core.xinput_proxy"]["message"].lower())
            # Restore proxy for next checks
            (bin_dir / "xinput1_4.dll.off").rename(bin_dir / "xinput1_4.dll")

            # 3. vise.log [ERROR] / [WARN] detection -> exit 1
            (bin_dir / "vise.log").write_text(
                "\n".join(
                    [
                        "[INFO] matched target image: build='1.0.2.1' executable='game_scarlett_master.exe' base=0x00007FFB10000000",
                        "[WARN] script-thread inline hook skipped (test warning)",
                        "[ERROR] failed to load plugin 'broken.asi': ABI mismatch",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            res_log = run_cli("doctor", str(launcher_root), "--json")
            self.assertEqual(res_log.returncode, 1)
            rep_log = json.loads(res_log.stdout)
            self.assertEqual(rep_log["status"], "unhealthy")
            self.assertEqual(len(rep_log["log"]["errors"]), 1)
            self.assertEqual(len(rep_log["log"]["warnings"]), 1)
            (bin_dir / "vise.log").unlink()

            # 4. Missing vise_core.dll -> exit 1 (unhealthy)
            (bin_dir / "vise_core.dll").unlink()
            res_nocore = run_cli("doctor", str(launcher_root), "--json")
            self.assertEqual(res_nocore.returncode, 1)
            rep_nocore = json.loads(res_nocore.stdout)
            self.assertEqual(rep_nocore["status"], "unhealthy")
            self.assertFalse(rep_nocore["runtime_binaries"]["vise_core.dll"]["exists"])
            checks_nocore = {c["id"]: c for c in rep_nocore["checks"]}
            self.assertEqual(checks_nocore["core.runtime"]["status"], "error")

    def test_mods_subcommand_layer1_layer2_rsc8_and_path_length_limit(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            launcher_root = root / "RunnerRoot"
            bin_dir = launcher_root / "bin"
            bin_dir.mkdir(parents=True)
            (bin_dir / "larp.exe").write_bytes(b"stub")

            # Layer 1 loose overrides (+ top-level README.txt ignored)
            (bin_dir / "mods").mkdir()
            (bin_dir / "mods" / "README.txt").write_text("readme\n", encoding="utf-8")
            (bin_dir / "mods" / "common" / "data").mkdir(parents=True)
            (bin_dir / "mods" / "common" / "data" / "handling.meta").write_text("<xml/>", encoding="utf-8")
            (bin_dir / "mods" / "Platform" / "Levels").mkdir(parents=True)
            (bin_dir / "mods" / "Platform" / "Levels" / "World.ymap").write_bytes(b"YMAP1234")

            # Layer 2 streaming assets: valid RSC8, invalid magic, ignored README/txt/ini, and >250B UTF-8 path
            stream_dir = bin_dir / "mods" / "stream"
            (stream_dir / "pack").mkdir(parents=True)
            (stream_dir / "README.txt").write_text("ignored\n", encoding="utf-8")
            (stream_dir / "notes.md").write_text("ignored\n", encoding="utf-8")
            (stream_dir / "config.ini").write_text("ignored\n", encoding="utf-8")
            (stream_dir / "adder.zdr").write_bytes(b"RSC8" + b"\x01\x02\x03\x04" * 16)
            (stream_dir / "pack" / "bad_asset.ztd").write_bytes(b"NOPE" + b"\x00" * 12)

            # Construct a cross-platform path > 250 UTF-8 bytes while staying well under Windows 260-char MAX_PATH
            # by using 2-byte UTF-8 characters ('é' = 2 bytes in UTF-8, 1 char in path).
            base_len = len(str(stream_dir).encode("utf-8"))
            needed_bytes = max(1, 260 - base_len)
            long_stem = "é" * ((needed_bytes // 2) + 8)
            long_file = stream_dir / f"{long_stem}.zft"
            long_file.write_bytes(b"RSC8" + b"\xAA" * 12)
            self.assertGreater(len(str(long_file).encode("utf-8")), 250)

            res = run_cli("mods", str(launcher_root), "--json")
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            data = json.loads(res.stdout)
            self.assertEqual(data["schema"], "vise.mods.v1")
            self.assertTrue(data["redirected"])
            self.assertEqual(data["summary"]["layer1_count"], 2)
            self.assertEqual(data["summary"]["layer1_mounts"], ["common", "platform"])
            self.assertEqual(data["summary"]["layer2_count"], 3)
            self.assertEqual(data["summary"]["layer2_rsc8_valid"], 2)
            self.assertEqual(data["summary"]["layer2_non_rsc8"], 1)
            self.assertEqual(data["summary"]["layer2_long_paths"], 1)
            self.assertEqual(data["summary"]["skipped_stream_ignored"], 3)

            l1_vfs = [item["vfs_path"] for item in data["layer1"]]
            self.assertIn("common:/data/handling.meta", l1_vfs)
            self.assertIn("platform:/levels/world.ymap", l1_vfs)
            self.assertTrue(all(not item["vfs_path"].startswith("stream:") for item in data["layer1"]))

            l2_by_rel = {item["rel_path"]: item for item in data["layer2"]}
            self.assertTrue(l2_by_rel["adder.zdr"]["is_rsc8"])
            self.assertEqual(l2_by_rel["adder.zdr"]["magic_hex"], "0x38435352")
            self.assertFalse(l2_by_rel["adder.zdr"]["path_too_long"])

            self.assertFalse(l2_by_rel["pack/bad_asset.ztd"]["is_rsc8"])
            self.assertEqual(l2_by_rel["pack/bad_asset.ztd"]["magic_hex"], "0x45504F4E")

            long_entry = l2_by_rel[f"{long_stem}.zft"]
            self.assertTrue(long_entry["is_rsc8"])
            self.assertTrue(long_entry["path_too_long"])
            self.assertFalse(long_entry["path_ok"])
            self.assertGreater(long_entry["path_bytes"], 250)

            # Plain text output check
            res_txt = run_cli("mods", str(launcher_root))
            self.assertEqual(res_txt.returncode, 0, res_txt.stdout + res_txt.stderr)
            self.assertIn("common:/data/handling.meta", res_txt.stdout)
            self.assertIn("NON-RSC8", res_txt.stdout)
            self.assertIn("PATH>250B", res_txt.stdout)

    def test_toggle_subcommand_roundtrip_and_non_vise_safety_guard(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            launcher_root = root / "IgnitionRunner"
            bin_dir = launcher_root / "bin"
            bin_dir.mkdir(parents=True)
            (bin_dir / "larp.exe").write_bytes(b"stub")
            proxy_bytes = build_minimal_pe64(["XInputGetState"])
            (bin_dir / "xinput1_4.dll").write_bytes(proxy_bytes)
            (bin_dir / "vise_core.dll").write_bytes(build_minimal_pe64(["vise_core_bootstrap"]))

            # 1. --status -> on (via auto-redirect)
            st1 = run_cli("toggle", str(launcher_root), "--status", "--json")
            self.assertEqual(st1.returncode, 0, st1.stdout + st1.stderr)
            st1_data = json.loads(st1.stdout)
            self.assertEqual(st1_data["schema"], "vise.toggle.v1")
            self.assertTrue(st1_data["redirected"])
            self.assertEqual(st1_data["state"], "on")

            # 2. --off -> renames xinput1_4.dll -> xinput1_4.dll.off
            off1 = run_cli("toggle", str(launcher_root), "--off", "--json")
            self.assertEqual(off1.returncode, 0, off1.stdout + off1.stderr)
            off1_data = json.loads(off1.stdout)
            self.assertEqual(off1_data["state"], "off")
            self.assertTrue(off1_data["changed"])
            self.assertFalse((bin_dir / "xinput1_4.dll").exists())
            self.assertTrue((bin_dir / "xinput1_4.dll.off").is_file())

            # 3. --status -> off; second --off is idempotent (changed=False)
            st2 = run_cli("toggle", str(launcher_root), "--status", "--json")
            self.assertEqual(json.loads(st2.stdout)["state"], "off")
            off2 = run_cli("toggle", str(launcher_root), "--off", "--json")
            self.assertEqual(off2.returncode, 0)
            self.assertFalse(json.loads(off2.stdout)["changed"])

            # 4. --on -> renames xinput1_4.dll.off -> xinput1_4.dll
            on1 = run_cli("toggle", str(launcher_root), "--on", "--json")
            self.assertEqual(on1.returncode, 0, on1.stdout + on1.stderr)
            on1_data = json.loads(on1.stdout)
            self.assertEqual(on1_data["state"], "on")
            self.assertTrue(on1_data["changed"])
            self.assertTrue((bin_dir / "xinput1_4.dll").is_file())
            self.assertFalse((bin_dir / "xinput1_4.dll.off").exists())
            self.assertEqual((bin_dir / "xinput1_4.dll").read_bytes(), proxy_bytes)

            # 5. Conflict guard: both xinput1_4.dll and xinput1_4.dll.off present -> refuses to clobber
            (bin_dir / "xinput1_4.dll.off").write_bytes(proxy_bytes)
            st_conf = run_cli("toggle", str(launcher_root), "--status", "--json")
            self.assertEqual(json.loads(st_conf.stdout)["state"], "conflict")
            on_conf = run_cli("toggle", str(launcher_root), "--on", "--json")
            self.assertEqual(on_conf.returncode, 2)
            self.assertIn("clobber", json.loads(on_conf.stdout)["error"].lower())

            # 6. Safety guard: non-VISE xinput1_4.dll when vise_core.dll is absent -> refuses to touch it
            non_vise_dir = root / "OtherModRunner"
            non_vise_dir.mkdir()
            third_party = b"THIRD_PARTY_XINPUT_DO_NOT_TOUCH"
            (non_vise_dir / "xinput1_4.dll").write_bytes(third_party)

            st_nv = run_cli("toggle", str(non_vise_dir), "--status", "--json")
            self.assertEqual(st_nv.returncode, 0)
            self.assertEqual(json.loads(st_nv.stdout)["state"], "non_vise")

            off_nv = run_cli("toggle", str(non_vise_dir), "--off", "--json")
            self.assertEqual(off_nv.returncode, 2)
            self.assertIn("vise_core.dll", json.loads(off_nv.stdout)["error"])
            self.assertEqual((non_vise_dir / "xinput1_4.dll").read_bytes(), third_party)
            self.assertFalse((non_vise_dir / "xinput1_4.dll.off").exists())

            on_nv = run_cli("toggle", str(non_vise_dir), "--on", "--json")
            self.assertEqual(on_nv.returncode, 2)
            self.assertIn("vise_core.dll", json.loads(on_nv.stdout)["error"])
            self.assertEqual((non_vise_dir / "xinput1_4.dll").read_bytes(), third_party)

    def test_mnk_subcommand_defaults_roundtrip_and_clamping(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            launcher_root = root / "MnkRunner"
            bin_dir = launcher_root / "bin"
            bin_dir.mkdir(parents=True)
            (bin_dir / "larp.exe").write_bytes(b"stub")
            ini_path = bin_dir / "plugins" / "vise-mnk.ini"

            # 1. Read defaults without creating vise-mnk.ini
            res_def = run_cli("mnk", str(launcher_root), "--json")
            self.assertEqual(res_def.returncode, 0, res_def.stdout + res_def.stderr)
            d_def = json.loads(res_def.stdout)
            self.assertEqual(d_def["schema"], "vise.mnk.v1")
            self.assertTrue(d_def["redirected"])
            self.assertFalse(d_def["file_exists"])
            self.assertFalse(d_def["updated"])
            self.assertFalse(ini_path.exists())
            self.assertTrue(d_def["config"]["enabled"])
            self.assertAlmostEqual(d_def["config"]["sensitivity"], 1.00)
            self.assertAlmostEqual(d_def["config"]["aim_sens_mult"], 0.60)
            self.assertAlmostEqual(d_def["config"]["deadzone_comp"], 0.14)
            self.assertFalse(d_def["config"]["invert_y"])

            # 2. Write valid settings and verify file content + read round-trip
            res_wr = run_cli(
                "mnk",
                str(launcher_root),
                "--disable",
                "--sens",
                "2.25",
                "--aim-sens",
                "0.85",
                "--deadzone",
                "0.20",
                "--invert-y",
                "true",
                "--json",
            )
            self.assertEqual(res_wr.returncode, 0, res_wr.stdout + res_wr.stderr)
            d_wr = json.loads(res_wr.stdout)
            self.assertTrue(d_wr["file_exists"])
            self.assertTrue(d_wr["updated"])
            self.assertEqual(d_wr["clamped"], [])
            self.assertTrue(ini_path.is_file())
            ini_text = ini_path.read_text(encoding="utf-8")
            self.assertIn("[vise-mnk]", ini_text)
            self.assertIn("enabled = 0", ini_text)
            self.assertIn("sensitivity = 2.25", ini_text)
            self.assertIn("aim_sens_mult = 0.85", ini_text)
            self.assertIn("deadzone_comp = 0.20", ini_text)
            self.assertIn("invert_y = 1", ini_text)

            # Read back via mnk (no write flags)
            res_rd = run_cli("mnk", str(launcher_root), "--json")
            self.assertEqual(res_rd.returncode, 0, res_rd.stdout + res_rd.stderr)
            d_rd = json.loads(res_rd.stdout)
            self.assertTrue(d_rd["file_exists"])
            self.assertFalse(d_rd["updated"])
            self.assertFalse(d_rd["config"]["enabled"])
            self.assertAlmostEqual(d_rd["config"]["sensitivity"], 2.25)
            self.assertAlmostEqual(d_rd["config"]["aim_sens_mult"], 0.85)
            self.assertAlmostEqual(d_rd["config"]["deadzone_comp"], 0.20)
            self.assertTrue(d_rd["config"]["invert_y"])

            # Partial update preserves existing float values
            res_part = run_cli("mnk", str(launcher_root), "--enable", "--invert-y", "false", "--json")
            self.assertEqual(res_part.returncode, 0, res_part.stdout + res_part.stderr)
            d_part = json.loads(res_part.stdout)
            self.assertTrue(d_part["config"]["enabled"])
            self.assertFalse(d_part["config"]["invert_y"])
            self.assertAlmostEqual(d_part["config"]["sensitivity"], 2.25)

            # 3. Range clamping (upper bounds)
            res_hi = run_cli(
                "mnk",
                str(launcher_root),
                "--sens",
                "99.0",
                "--aim-sens",
                "5.5",
                "--deadzone",
                "1.5",
                "--json",
            )
            self.assertEqual(res_hi.returncode, 0, res_hi.stdout + res_hi.stderr)
            d_hi = json.loads(res_hi.stdout)
            self.assertAlmostEqual(d_hi["config"]["sensitivity"], 5.00)
            self.assertAlmostEqual(d_hi["config"]["aim_sens_mult"], 1.50)
            self.assertAlmostEqual(d_hi["config"]["deadzone_comp"], 0.35)
            self.assertEqual(len(d_hi["clamped"]), 3)

            # 4. Range clamping (lower bounds) + plain text output check
            res_lo = run_cli(
                "mnk",
                str(launcher_root),
                "--sens",
                "0.01",
                "--aim-sens",
                "-1.0",
                "--deadzone",
                "-0.25",
            )
            self.assertEqual(res_lo.returncode, 0, res_lo.stdout + res_lo.stderr)
            self.assertIn("[CLAMPED] sensitivity", res_lo.stdout)
            self.assertIn("sensitivity         : 0.10", res_lo.stdout)
            self.assertIn("aim_sens_mult       : 0.15", res_lo.stdout)
            self.assertIn("deadzone_comp       : 0.00", res_lo.stdout)

    def test_doctor_validates_mnk_ini_and_menu_settings_json(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # 1. Valid vise-mnk.ini + valid vise-menu-settings.json -> HEALTHY
            (target / "plugins" / "vise-mnk.ini").write_text(
                "[vise-mnk]\nenabled = 1\nsensitivity = 1.50\naim_sens_mult = 0.70\ndeadzone_comp = 0.15\n",
                encoding="utf-8",
            )
            (target / "plugins" / "vise-menu-settings.json").write_text(
                json.dumps({"schema": "vise.menu.settings.v1", "ui_scale": 1.0}) + "\n",
                encoding="utf-8",
            )
            res_ok = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            rep_ok = json.loads(res_ok.stdout)
            self.assertEqual(rep_ok["status"], "healthy")
            self.assertTrue(rep_ok["plugin_configs"]["vise_mnk_ini"]["ok"])
            self.assertTrue(rep_ok["plugin_configs"]["vise_menu_settings_json"]["ok"])

            # 2. Clamped MnK value + unknown key + corrupt menu settings JSON -> WARNINGS
            (target / "plugins" / "vise-mnk.ini").write_text(
                "[vise-mnk]\nsensitivity = 9.99\nbogus_opt = 1\n",
                encoding="utf-8",
            )
            (target / "plugins" / "vise-menu-settings.json").write_text(
                "{broken json",
                encoding="utf-8",
            )
            res_warn = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_warn.returncode, 0, res_warn.stdout + res_warn.stderr)
            rep_warn = json.loads(res_warn.stdout)
            self.assertEqual(rep_warn["status"], "warnings")
            self.assertEqual(len(rep_warn["plugin_configs"]["vise_mnk_ini"]["clamped"]), 1)
            self.assertEqual(len(rep_warn["plugin_configs"]["vise_mnk_ini"]["warnings"]), 1)
            self.assertFalse(rep_warn["plugin_configs"]["vise_menu_settings_json"]["ok"])

            # 3. Invalid non-numeric MnK value -> UNHEALTHY
            (target / "plugins" / "vise-mnk.ini").write_text(
                "[vise-mnk]\nsensitivity = notanumber\n",
                encoding="utf-8",
            )
            res_err = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_err.returncode, 1)
            rep_err = json.loads(res_err.stdout)
            self.assertEqual(rep_err["status"], "unhealthy")
            self.assertFalse(rep_err["plugin_configs"]["vise_mnk_ini"]["ok"])

    def test_doctor_v031_legacy_demos_script_context_and_log_health(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Clean runner, no vise.log yet: new checks are ok and non-fatal.
            res_clean = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_clean.returncode, 0, res_clean.stdout + res_clean.stderr)
            clean = json.loads(res_clean.stdout)
            self.assertEqual(clean["status"], "healthy")
            clean_checks = {c["id"]: c for c in clean["checks"]}
            self.assertEqual(clean_checks["runtime.legacy_demos"]["status"], "ok")
            self.assertEqual(clean_checks["profiles.script_context"]["status"], "ok")
            self.assertEqual(clean_checks["log.runtime_health"]["status"], "ok")
            self.assertIn("not launched", clean_checks["log.runtime_health"]["message"])
            self.assertFalse(clean["log"]["exists"])
            self.assertEqual(clean["log"]["runtime_faults"]["fault_count"], 0)

            # Stale pre-v0.3.1 profile: JSON parses, hooks.script_context missing.
            stale = json.loads((target / "profiles" / "1.0.2.1.json").read_text(encoding="utf-8"))
            del stale["hooks"]["script_context"]
            (target / "profiles" / "1.0.2.1.json").write_text(
                json.dumps(stale, indent=2) + "\n", encoding="utf-8"
            )
            (target / "scripts" / "reminder.luau").write_text(
                "while true do vise.log('tick') end\n", encoding="utf-8"
            )
            (target / "plugins" / "hello.asi").write_bytes(
                build_minimal_pe64(["vise_plugin_init", "vise_plugin_shutdown"])
            )
            (target / "vise.log").write_text(
                "[INFO] matched target image: build='1.0.2.1' executable='game_scarlett_master.exe' base=0x1000\n"
                "[INFO] loaded default profile settings\n",
                encoding="utf-8",
            )

            res_warn = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_warn.returncode, 0, res_warn.stdout + res_warn.stderr)
            warned = json.loads(res_warn.stdout)
            self.assertEqual(warned["status"], "warnings")
            warn_checks = {c["id"]: c for c in warned["checks"]}
            self.assertEqual(warn_checks["profiles.script_context"]["status"], "warn")
            self.assertIn("pre-v0.3.1", warn_checks["profiles.script_context"]["message"])
            self.assertIn("Install-VISE.cmd", warn_checks["profiles.script_context"]["fix"])
            self.assertEqual(warn_checks["runtime.legacy_demos"]["status"], "warn")
            self.assertIn("reminder.luau", warn_checks["runtime.legacy_demos"]["message"])
            self.assertIn("hello.asi", warn_checks["runtime.legacy_demos"]["message"])
            self.assertIn("stutter", warn_checks["runtime.legacy_demos"]["message"])
            self.assertIn("toggle", warn_checks["runtime.legacy_demos"]["fix"])
            self.assertEqual(warn_checks["log.runtime_health"]["status"], "ok")

            res_plain = run_cli("doctor", "--target", str(target))
            self.assertEqual(res_plain.returncode, 0, res_plain.stderr)
            self.assertIn("WARN", res_plain.stdout)
            self.assertIn("script_context", res_plain.stdout)
            self.assertIn("reminder.luau", res_plain.stdout)

            # Restore a fresh locate-based profile (PR #17 format) and remove demos, then plant
            # a long log whose only in-tail fault is past the 64 KiB window plus a replaced bad byte.
            fresh = json.loads(sample_profile_bytes().decode("utf-8"))
            fresh["hooks"]["script_context"] = {
                "locate": [{"name": "function", "scan": "56 48 83 EC 30"}]
            }
            (target / "profiles" / "1.0.2.1.json").write_text(
                json.dumps(fresh, indent=2) + "\n", encoding="utf-8"
            )
            (target / "scripts" / "reminder.luau").unlink()
            (target / "plugins" / "hello.asi").unlink()
            filler = ("[INFO] idle frame\n" * 4000).encode("utf-8")
            payload = (
                b"ancient fault outside the tail window\n"
                + filler
                + b"\xff"
                + b"[INFO] unhandled exception in script VM\n"
                + b"SEH fault while ticking\n"
            )
            self.assertGreater(len(payload), 64 * 1024)
            (target / "vise.log").write_bytes(payload)

            res_faults = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_faults.returncode, 0, res_faults.stdout + res_faults.stderr)
            faulted = json.loads(res_faults.stdout)
            fault_checks = {c["id"]: c for c in faulted["checks"]}
            self.assertEqual(fault_checks["runtime.legacy_demos"]["status"], "ok")
            self.assertEqual(fault_checks["profiles.script_context"]["status"], "ok")
            self.assertEqual(fault_checks["log.runtime_health"]["status"], "warn")
            self.assertEqual(faulted["log"]["runtime_faults"]["fault_count"], 2)
            self.assertIn("SEH fault", fault_checks["log.runtime_health"]["message"])
            self.assertNotIn("ancient fault", fault_checks["log.runtime_health"]["message"])
            self.assertEqual(faulted["status"], "warnings")


    def test_doctor_deep_vise_ini_validation_sections_duplicates_types_and_bounds(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # 1. Duplicate keys (case-insensitive) warn without failing exit code when values are valid.
            (target / "vise.ini").write_text(
                "[vise]\n"
                "tick_hz = 60\n"
                "TICK_HZ = 120\n"
                "poll_interval_ms = 25\n"
                "enable_plugin_watch = 1\n"
                "enable_overlay = false\n",
                encoding="utf-8",
            )
            res_dup = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_dup.returncode, 0, res_dup.stdout + res_dup.stderr)
            rep_dup = json.loads(res_dup.stdout)
            self.assertEqual(rep_dup["status"], "warnings")
            self.assertEqual(len(rep_dup["config"]["duplicate_keys"]), 1)
            cfg_chk = next(c for c in rep_dup["checks"] if c["id"] == "config.vise_ini")
            self.assertIn("enable_plugin_watch=true", cfg_chk["message"])
            dup_chk = next(c for c in rep_dup["checks"] if c["id"] == "config.vise_ini.duplicate_key.tick_hz")
            self.assertEqual(dup_chk["severity"], "warn")
            self.assertEqual(dup_chk["status"], "warn")
            self.assertEqual(dup_chk["path"], str(target / "vise.ini"))
            self.assertIn("duplicate", dup_chk["message"].lower())
            self.assertTrue(dup_chk["fix"])

            # 2. Unknown section, unknown keys with typo suggestions, invalid types, and out-of-range bounds.
            (target / "vise.ini").write_text(
                "[runtime]\n"
                "tick_rate = 60\n"
                "max_script_bytes = 65536\n"
                "instruction_limit = 500000\n"
                "[vise]\n"
                "tick_hz = fast\n"
                "poll_interval_ms = 2\n"
                "log_level = verbose\n"
                "enable_overlay = maybe\n"
                "enable_plugin_watch = maybe\n"
                "max_source_bytes = 2048\n"
                "max_storage_bytes = huge\n",
                encoding="utf-8",
            )
            res_bad = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_bad.returncode, 1)
            rep_bad = json.loads(res_bad.stdout)
            self.assertEqual(rep_bad["status"], "unhealthy")
            self.assertFalse(rep_bad["config"]["ok"])
            ini_checks = [c for c in rep_bad["checks"] if c["id"] == "config.vise_ini"]
            self.assertGreaterEqual(len(ini_checks), 10)
            for chk in ini_checks:
                self.assertEqual(chk["severity"], "error")
                self.assertEqual(chk["path"], str(target / "vise.ini"))
                self.assertTrue(chk["fix"])

            combined_fixes = "\n".join(c["fix"] for c in ini_checks)
            combined_msgs = "\n".join(c["message"] for c in ini_checks)
            self.assertIn("unsupported section '[runtime]'", combined_msgs)
            self.assertIn("[luau]", combined_fixes)
            self.assertIn("tick_hz", combined_fixes)
            self.assertIn("max_source_bytes", combined_fixes)
            self.assertIn("instruction_limit", combined_msgs)
            self.assertIn("invalid integer for tick_hz", combined_msgs)
            self.assertIn("poll_interval_ms=2 is out of range [5, 1000]", combined_msgs)
            self.assertIn("invalid log_level", combined_msgs)
            self.assertIn("invalid boolean for enable_overlay", combined_msgs)
            self.assertIn("invalid boolean for enable_plugin_watch", combined_msgs)
            self.assertIn("invalid integer for max_storage_bytes", combined_msgs)

            # 3. Embedded NUL byte rejected like core_config.cpp.
            (target / "vise.ini").write_bytes(b"[vise]\ntick_hz = 60\x00\n")
            res_nul = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_nul.returncode, 1)
            rep_nul = json.loads(res_nul.stdout)
            nul_chk = next(c for c in rep_nul["checks"] if c["id"] == "config.vise_ini")
            self.assertEqual(nul_chk["severity"], "error")
            self.assertIn("NUL", nul_chk["message"])
            self.assertEqual(nul_chk["path"], str(target / "vise.ini"))
            self.assertTrue(nul_chk["fix"])

    def test_doctor_plugin_conflicts_broken_symlinks_and_zero_byte_binaries(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            plugins_dir = target / "plugins"
            disabled_dir = plugins_dir / ".disabled"
            disabled_dir.mkdir(exist_ok=True)

            valid_pe = build_minimal_pe64(["vise_plugin_init", "vise_plugin_shutdown"])
            valid_elf = build_minimal_elf64(["vise_plugin_init", "vise_plugin_shutdown"])

            # Case-insensitive colliding .asi basenames (same extension -> error)
            (plugins_dir / "MyMod.asi").write_bytes(valid_pe)
            (plugins_dir / "mymod.asi").write_bytes(valid_pe)
            case_sensitive_fs = (
                sum(1 for p in plugins_dir.iterdir() if p.name.lower() == "mymod.asi") == 2
            )

            # Cross-extension basename collision (.asi + .so -> warn)
            (plugins_dir / "crossmod.asi").write_bytes(valid_pe)
            (plugins_dir / "crossmod.so").write_bytes(valid_elf)

            # Enabled + disabled duplicate name collision (warn)
            (disabled_dir / "vise-menu.asi").write_bytes(valid_pe)

            # Zero-byte active & disabled plugin binaries
            (plugins_dir / "empty_mod.asi").write_bytes(b"")
            (disabled_dir / "empty_disabled.asi").write_bytes(b"")

            # Broken symlinks in plugins/ (error) and plugins/.disabled/ (warn)
            symlinks_supported = True
            try:
                os.symlink(str(root / "nonexistent_plugin.asi"), plugins_dir / "dead_link.asi")
                os.symlink(str(root / "nonexistent_disabled.asi"), disabled_dir / "dead_disabled.asi")
            except OSError:
                symlinks_supported = False

            res = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            checks = {c["id"]: c for c in report["checks"]}

            # Case-insensitive same-extension collision
            if case_sensitive_fs:
                self.assertEqual(checks["plugins.conflict.basename.mymod"]["severity"], "error")
                self.assertEqual(checks["plugins.conflict.basename.mymod"]["path"], str(plugins_dir))
                self.assertIn("MyMod.asi", checks["plugins.conflict.basename.mymod"]["message"])
                self.assertIn("mymod.asi", checks["plugins.conflict.basename.mymod"]["message"])
                self.assertTrue(checks["plugins.conflict.basename.mymod"]["fix"])

            # Cross-extension basename collision
            self.assertEqual(checks["plugins.conflict.basename.crossmod"]["severity"], "warn")
            self.assertEqual(checks["plugins.conflict.basename.crossmod"]["path"], str(plugins_dir))
            self.assertTrue(checks["plugins.conflict.basename.crossmod"]["fix"])

            # Enabled + disabled collision
            self.assertEqual(checks["plugins.conflict.enabled_disabled.vise-menu.asi"]["severity"], "warn")
            self.assertEqual(
                checks["plugins.conflict.enabled_disabled.vise-menu.asi"]["path"],
                str(disabled_dir / "vise-menu.asi"),
            )
            self.assertTrue(checks["plugins.conflict.enabled_disabled.vise-menu.asi"]["fix"])

            # Zero-byte binaries
            self.assertEqual(checks["plugins.zero_byte.empty_mod.asi"]["severity"], "error")
            self.assertEqual(checks["plugins.zero_byte.empty_mod.asi"]["path"], str(plugins_dir / "empty_mod.asi"))
            self.assertTrue(checks["plugins.zero_byte.empty_mod.asi"]["fix"])
            self.assertEqual(checks["plugins.zero_byte.disabled.empty_disabled.asi"]["severity"], "warn")
            self.assertEqual(
                checks["plugins.zero_byte.disabled.empty_disabled.asi"]["path"],
                str(disabled_dir / "empty_disabled.asi"),
            )

            # Broken symlinks
            if symlinks_supported:
                self.assertEqual(checks["plugins.broken_symlink.dead_link.asi"]["severity"], "error")
                self.assertEqual(
                    checks["plugins.broken_symlink.dead_link.asi"]["path"],
                    str(plugins_dir / "dead_link.asi"),
                )
                self.assertTrue(checks["plugins.broken_symlink.dead_link.asi"]["fix"])
                self.assertEqual(checks["plugins.broken_symlink.disabled.dead_disabled.asi"]["severity"], "warn")

            # Structured plugins_layout summary
            layout = report["plugins_layout"]
            if symlinks_supported:
                self.assertEqual(len(layout["broken_symlinks"]), 2)
            self.assertEqual(len(layout["zero_byte_plugins"]), 2)
            self.assertEqual(len(layout["basename_conflicts"]), 2 if case_sensitive_fs else 1)
            self.assertEqual(len(layout["enabled_disabled_conflicts"]), 1)

    def test_doctor_luau_script_health_oversized_broken_require_and_symlinks(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            scripts_dir = target / "scripts"
            lib_dir = scripts_dir / "lib"
            lib_dir.mkdir(parents=True, exist_ok=True)
            (lib_dir / "good_helper.luau").write_text("return { ok = true }\n", encoding="utf-8")

            # Valid require() + commented-out require() should produce zero require errors.
            (scripts_dir / "clean_req.luau").write_text(
                '-- local nope = require("commented_missing")\n'
                '--[[ local also_nope = require("block_comment_missing") ]]\n'
                'local H = require("good_helper")\n'
                'vise.log(tostring(H.ok))\n',
                encoding="utf-8",
            )

            # Oversized script exceeding 262,144 B watcher cap.
            (scripts_dir / "oversized_script.luau").write_text(
                "-- " + ("X" * 270000) + "\nvise.log('big')\n",
                encoding="utf-8",
            )

            # Broken local require() targets (missing module + unsafe traversal).
            (scripts_dir / "broken_req.luau").write_text(
                'local A = require("does_not_exist")\n'
                'local B = require("../escape")\n',
                encoding="utf-8",
            )

            # Valid symlinked script (DirectoryWatch skips symlinks -> warn) and broken symlink (-> error).
            external_script = root / "external_mod.luau"
            external_script.write_text("vise.log('ext')\n", encoding="utf-8")
            symlinks_supported = True
            try:
                os.symlink(str(external_script), scripts_dir / "linked_mod.luau")
                os.symlink(str(root / "missing_script.luau"), scripts_dir / "dead_link.luau")
            except OSError:
                symlinks_supported = False

            res = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            checks = {c["id"]: c for c in report["checks"]}

            # Clean script with valid require() and commented require() has no require error.
            self.assertNotIn("script.clean_req.luau.require", checks)

            # Oversized script flagged with path and fix hint.
            oversized_chk = checks["script.oversized_script.luau"]
            self.assertEqual(oversized_chk["severity"], "warn")
            self.assertEqual(oversized_chk["path"], str(scripts_dir / "oversized_script.luau"))
            self.assertIn("262144", oversized_chk["message"])
            self.assertTrue(oversized_chk["fix"])

            # Broken local require() targets flagged as error with path and fix hint.
            req_chk = checks["script.broken_req.luau.require"]
            self.assertEqual(req_chk["severity"], "error")
            self.assertEqual(req_chk["path"], str(scripts_dir / "broken_req.luau"))
            self.assertIn("does_not_exist", req_chk["message"])
            self.assertIn("../escape", req_chk["message"])
            self.assertTrue(req_chk["fix"])
            broken_script_rec = next(s for s in report["scripts"] if s["name"] == "broken_req.luau")
            self.assertEqual(len(broken_script_rec["broken_requires"]), 2)

            if symlinks_supported:
                # Symlinked scripts flagged accurately.
                sym_chk = checks["script.linked_mod.luau.symlink"]
                self.assertEqual(sym_chk["severity"], "warn")
                self.assertEqual(sym_chk["path"], str(scripts_dir / "linked_mod.luau"))
                self.assertIn("DirectoryWatch", sym_chk["message"])
                self.assertTrue(sym_chk["fix"])

                dead_sym_chk = checks["script.dead_link.luau.symlink"]
                self.assertEqual(dead_sym_chk["severity"], "error")
                self.assertEqual(dead_sym_chk["path"], str(scripts_dir / "dead_link.luau"))
                self.assertTrue(dead_sym_chk["fix"])

                # Symlinked scripts/ directory itself flagged as error.
                real_scripts = root / "real_scripts_dir"
                real_scripts.mkdir()
                shutil.rmtree(scripts_dir)
                os.symlink(str(real_scripts), scripts_dir)
                res_dir_sym = run_cli("doctor", "--target", str(target), "--json")
                self.assertEqual(res_dir_sym.returncode, 1)
                rep_dir_sym = json.loads(res_dir_sym.stdout)
                dir_sym_checks = {c["id"]: c for c in rep_dir_sym["checks"]}
                self.assertEqual(dir_sym_checks["scripts.dir_symlink"]["severity"], "error")
                self.assertEqual(dir_sym_checks["scripts.dir_symlink"]["path"], str(scripts_dir))
                self.assertTrue(dir_sym_checks["scripts.dir_symlink"]["fix"])

    def test_doctor_json_checks_always_include_severity_and_actionable_fixes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )
            res = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            report = json.loads(res.stdout)
            self.assertTrue(report["checks"])
            for chk in report["checks"]:
                self.assertIn(chk["severity"], ("ok", "warn", "error"))
                self.assertEqual(chk["severity"], chk["status"])
                self.assertTrue(chk["id"])
                self.assertTrue(chk["message"])
                if chk["severity"] != "ok":
                    self.assertTrue(chk.get("fix"), f"missing fix hint on {chk['id']}")

    def test_install_refuses_symlinks_on_targets_manifest_backup_and_dry_run(self) -> None:
        if not hasattr(os, "symlink"):
            self.skipTest("os.symlink not supported on this platform")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)

            outside_manifest = root / "outside_manifest.txt"
            outside_manifest.write_text("KEEP-MANIFEST", encoding="utf-8")
            outside_bak = root / "outside_bak.bin"
            outside_ini = root / "outside_ini.txt"
            outside_ini.write_text("KEEP-INI", encoding="utf-8")

            # 1. Symlinked manifest must fail in both --dry-run and real install without touching outside file.
            t1 = root / "runner_manifest_sym"
            t1.mkdir()
            try:
                os.symlink(str(outside_manifest), t1 / ".vise-manage-manifest.json")
            except (OSError, NotImplementedError):
                self.skipTest("symlinks unavailable without elevated privileges on this platform")
            for extra in (["--dry-run"], []):
                res = run_cli("install", "--target", str(t1), "--bundle", str(win_zip), *extra, "--json")
                self.assertEqual(res.returncode, 2, res.stdout + res.stderr)
                self.assertIn("symlink", json.loads(res.stdout)["error"].lower())
                self.assertEqual(outside_manifest.read_text(encoding="utf-8"), "KEEP-MANIFEST")

            # 2. Symlinked vise.ini must be refused.
            t2 = root / "runner_ini_sym"
            t2.mkdir()
            os.symlink(str(outside_ini), t2 / "vise.ini")
            res2 = run_cli("install", "--target", str(t2), "--bundle", str(win_zip), "--force-config", "--json")
            self.assertEqual(res2.returncode, 2, res2.stdout + res2.stderr)
            self.assertIn("symlink", json.loads(res2.stdout)["error"].lower())
            self.assertEqual(outside_ini.read_text(encoding="utf-8"), "KEEP-INI")

            # 3. Symlinked plugins/ directory must be refused (even in --dry-run).
            t3 = root / "runner_plugins_sym"
            t3.mkdir()
            ext_plugins = root / "ext_plugins"
            ext_plugins.mkdir()
            os.symlink(str(ext_plugins), t3 / "plugins")
            res3 = run_cli("install", "--target", str(t3), "--bundle", str(win_zip), "--dry-run", "--json")
            self.assertEqual(res3.returncode, 2, res3.stdout + res3.stderr)
            self.assertIn("symlink", json.loads(res3.stdout)["error"].lower())

            # 4. Dangling symlink at xinput1_4.dll.pre-vise.bak must be refused and not create outside file.
            t4 = root / "runner_bak_sym"
            t4.mkdir()
            (t4 / "xinput1_4.dll").write_bytes(b"THIRD-PARTY-XINPUT")
            os.symlink(str(outside_bak), t4 / "xinput1_4.dll.pre-vise.bak")
            res4 = run_cli("install", "--target", str(t4), "--bundle", str(win_zip), "--json")
            self.assertEqual(res4.returncode, 2, res4.stdout + res4.stderr)
            self.assertIn("symlink", json.loads(res4.stdout)["error"].lower())
            self.assertFalse(outside_bak.exists())

    def test_install_windows_uppercase_core_and_xinput_preserve_backup_guard(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle_zip = root / "upper_win.zip"
            with zipfile.ZipFile(bundle_zip, "w") as zf:
                zf.writestr("VISE_CORE.DLL", build_minimal_pe64(["vise_core_bootstrap"]))
                zf.writestr("XINPUT1_4.DLL", build_minimal_pe64(["XInputGetState"]))
                zf.writestr("profiles/1.0.2.1.json", json.dumps({"schema": "vise.profile.v1", "build": "1.0.2.1"}))

            target = root / "runner"
            target.mkdir()
            (target / "xinput1_4.dll").write_bytes(b"EXISTING-NON-VISE-PROXY")

            res = run_cli("install", "--target", str(target), "--bundle", str(bundle_zip), "--platform", "windows", "--json")
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            payload = json.loads(res.stdout)
            self.assertTrue((target / "vise_core.dll").is_file())
            self.assertTrue((target / "xinput1_4.dll").is_file())
            self.assertTrue((target / "xinput1_4.dll.pre-vise.bak").is_file())
            self.assertEqual((target / "xinput1_4.dll.pre-vise.bak").read_bytes(), b"EXISTING-NON-VISE-PROXY")
            self.assertTrue(any(a["action"] == "backup" and a["path"] == "xinput1_4.dll" for a in payload["actions"]))

    def test_install_rejects_corrupt_archives_special_files_and_case_collisions(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target = root / "runner"

            # 1. Corrupt ZIP returns clean JSON CliError (exit 2, no traceback).
            bad_zip = root / "corrupt.zip"
            bad_zip.write_bytes(b"not-a-valid-zip-file")
            res_zip = run_cli("install", "--target", str(target), "--bundle", str(bad_zip), "--json")
            self.assertEqual(res_zip.returncode, 2, res_zip.stdout + res_zip.stderr)
            self.assertIn("Failed to read ZIP bundle", json.loads(res_zip.stdout)["error"])

            # 2. Corrupt tar.gz returns clean JSON CliError (exit 2, no traceback).
            bad_tar = root / "corrupt.tar.gz"
            bad_tar.write_bytes(b"not-a-valid-tar-gz")
            res_tar = run_cli("install", "--target", str(target), "--bundle", str(bad_tar), "--json")
            self.assertEqual(res_tar.returncode, 2, res_tar.stdout + res_tar.stderr)
            self.assertIn("Failed to read tar bundle", json.loads(res_tar.stdout)["error"])

            # 3. Case-colliding ZIP entries rejected.
            dup_zip = root / "dup.zip"
            with zipfile.ZipFile(dup_zip, "w") as zf:
                zf.writestr("vise_core.dll", build_minimal_pe64(["vise_core_bootstrap"]))
                zf.writestr("VISE_CORE.DLL", build_minimal_pe64(["vise_core_bootstrap"]))
            res_dup = run_cli("install", "--target", str(target), "--bundle", str(dup_zip), "--json")
            self.assertEqual(res_dup.returncode, 2, res_dup.stdout + res_dup.stderr)
            self.assertIn("case-colliding", json.loads(res_dup.stdout)["error"].lower())

            # 4. Special FIFO entry in tar rejected.
            fifo_tar = root / "fifo.tar.gz"
            with tarfile.open(fifo_tar, "w:gz") as tf:
                ti = tarfile.TarInfo("plugins/evil_pipe")
                ti.type = tarfile.FIFOTYPE
                tf.addfile(ti)
            res_fifo = run_cli("install", "--target", str(target), "--bundle", str(fifo_tar), "--json")
            self.assertEqual(res_fifo.returncode, 2, res_fifo.stdout + res_fifo.stderr)
            self.assertIn("special file", json.loads(res_fifo.stdout)["error"].lower())

    def test_plugins_and_scripts_reject_non_managed_extensions_and_symlinks(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target = root / "runner"
            plugins_dir = target / "plugins"
            scripts_dir = target / "scripts"
            plugins_dir.mkdir(parents=True)
            scripts_dir.mkdir(parents=True)

            # Non-plugin and non-script files sitting inside plugins/ and scripts/.
            mnk_ini = plugins_dir / "vise-mnk.ini"
            mnk_ini.write_text("[vise-mnk]\nenabled = 1\n", encoding="utf-8")
            readme = scripts_dir / "README.md"
            readme.write_text("# Notes\n", encoding="utf-8")

            res_p = run_cli("plugins", "disable", "vise-mnk.ini", "--target", str(target), "--json")
            self.assertEqual(res_p.returncode, 2, res_p.stdout + res_p.stderr)
            self.assertIn("non-plugin", json.loads(res_p.stdout)["error"].lower())
            self.assertTrue(mnk_ini.is_file())

            res_s = run_cli("scripts", "disable", "README.md", "--target", str(target), "--json")
            self.assertEqual(res_s.returncode, 2, res_s.stdout + res_s.stderr)
            self.assertIn("non-script", json.loads(res_s.stdout)["error"].lower())
            self.assertTrue(readme.is_file())

            # Symlinked plugin and dangling destination symlink (skip symlink portion on unprivileged NTFS).
            ext_asi = root / "ext.asi"
            ext_asi.write_bytes(build_minimal_pe64(["vise_plugin_init"]))
            symlinks_supported = hasattr(os, "symlink")
            if symlinks_supported:
                try:
                    os.symlink(str(ext_asi), plugins_dir / "linked.asi")
                except (OSError, NotImplementedError):
                    symlinks_supported = False
            if symlinks_supported:
                res_sym = run_cli("plugins", "disable", "linked.asi", "--target", str(target), "--json")
                self.assertEqual(res_sym.returncode, 2, res_sym.stdout + res_sym.stderr)
                self.assertIn("symlink", json.loads(res_sym.stdout)["error"].lower())
                self.assertTrue(ext_asi.is_file())

                real_asi = plugins_dir / "hello.asi"
                real_asi.write_bytes(build_minimal_pe64(["vise_plugin_init"]))
                disabled_dir = plugins_dir / ".disabled"
                disabled_dir.mkdir()
                os.symlink(str(root / "nonexistent_target.asi"), disabled_dir / "hello.asi")
                res_dst = run_cli("plugins", "disable", "hello.asi", "--target", str(target), "--json")
                self.assertEqual(res_dst.returncode, 2, res_dst.stdout + res_dst.stderr)
                self.assertIn("symlink", json.loads(res_dst.stdout)["error"].lower())
                self.assertTrue(real_asi.is_file())

    def test_toggle_and_mnk_refuse_symlinks(self) -> None:
        if not hasattr(os, "symlink"):
            self.skipTest("os.symlink not supported on this platform")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target = root / "runner"
            plugins_dir = target / "plugins"
            plugins_dir.mkdir(parents=True)
            (target / "vise_core.dll").write_bytes(build_minimal_pe64(["vise_core_bootstrap"]))
            (target / "xinput1_4.dll").write_bytes(build_minimal_pe64(["XInputGetState"]))

            # Dangling symlink at xinput1_4.dll.off must prevent toggle --off.
            try:
                os.symlink(str(root / "outside_proxy.off"), target / "xinput1_4.dll.off")
            except (OSError, NotImplementedError):
                self.skipTest("symlinks unavailable without elevated privileges on this platform")
            res_tog = run_cli("toggle", str(target), "--off", "--json")
            self.assertEqual(res_tog.returncode, 2, res_tog.stdout + res_tog.stderr)
            self.assertIn("symlink", json.loads(res_tog.stdout)["error"].lower())
            self.assertTrue((target / "xinput1_4.dll").is_file())

            # Symlinked plugins/vise-mnk.ini must prevent mnk --enable from overwriting outside file.
            outside_mnk = root / "outside_mnk.ini"
            outside_mnk.write_text("KEEP-MNK", encoding="utf-8")
            os.symlink(str(outside_mnk), plugins_dir / "vise-mnk.ini")
            res_mnk = run_cli("mnk", str(target), "--enable", "--json")
            self.assertEqual(res_mnk.returncode, 2, res_mnk.stdout + res_mnk.stderr)
            self.assertIn("symlink", json.loads(res_mnk.stdout)["error"].lower())
            self.assertEqual(outside_mnk.read_text(encoding="utf-8"), "KEEP-MNK")

    def test_enforce_safe_default_vise_ini_deduplicates_overlay_and_bounds(self) -> None:
        import importlib.util

        spec = importlib.util.spec_from_file_location("vise_manage_mod", str(CLI_PATH))
        self.assertIsNotNone(spec)
        assert spec is not None and spec.loader is not None
        mod = importlib.util.module_from_spec(spec)
        sys.modules["vise_manage_mod"] = mod
        spec.loader.exec_module(mod)

        # Duplicate enable_overlay lines (true then false, or false then true) collapse to a single false.
        for raw_ini in (
            b"[vise]\nenable_overlay = true\nenable_overlay = false\n",
            b"[vise]\nenable_overlay = false\nenable_overlay = true\n",
        ):
            safe = mod.enforce_safe_default_vise_ini(raw_ini).decode("utf-8")
            parsed = mod.parse_vise_ini_text(safe)
            self.assertTrue(parsed.ok, parsed.errors)
            self.assertIs(parsed.config["enable_overlay"], False)
            self.assertEqual(parsed.duplicate_keys, [])
            self.assertEqual(safe.lower().count("enable_overlay"), 1)

        # Bounded stream reader enforces both per-entry and remaining-total limits.
        with self.assertRaises(mod.CliError):
            mod._read_bounded_stream(io.BytesIO(b"A" * 20), 10, 100, "big.bin")
        with self.assertRaises(mod.CliError):
            mod._read_bounded_stream(io.BytesIO(b"A" * 20), 100, 10, "total.bin")
        self.assertEqual(mod._read_bounded_stream(io.BytesIO(b"OK"), 10, 10, "ok.bin"), b"OK")

        # inspect_binary_file enforces MAX_BINARY_INSPECT_BYTES without reading oversized files.
        with tempfile.TemporaryDirectory() as tmp:
            big = Path(tmp) / "oversized.dll"
            big.write_bytes(b"MZ" + b"\x00" * 128)
            orig_cap = mod.MAX_BINARY_INSPECT_BYTES
            try:
                mod.MAX_BINARY_INSPECT_BYTES = 64
                info = mod.inspect_binary_file(big)
                self.assertFalse(info.valid)
                self.assertIn("maximum inspection size", info.error or "")
            finally:
                mod.MAX_BINARY_INSPECT_BYTES = orig_cap

    def test_doctor_accepts_luau_section_and_warns_on_keys_it_ignores(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # 1. Luau limits under [luau] are valid, as core_config.cpp and luau_config.cpp read them.
            (target / "vise.ini").write_text(
                "[vise]\n"
                "tick_hz = 60\n"
                "enable_overlay = false\n"
                "[luau]\n"
                "max_scripts = 16\n"
                "max_source_bytes = 131072\n"
                "max_storage_bytes = 131072\n",
                encoding="utf-8",
            )
            res_ok = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            rep_ok = json.loads(res_ok.stdout)
            self.assertTrue(rep_ok["config"]["ok"])
            self.assertEqual(rep_ok["config"]["values"]["max_scripts"], 16)
            self.assertEqual(rep_ok["config"]["values"]["max_storage_bytes"], 131072)
            self.assertEqual(rep_ok["config"]["ignored_luau_keys"], [])
            limits_chk = next(c for c in rep_ok["checks"] if c["id"] == "config.luau_limits")
            self.assertEqual(limits_chk["severity"], "ok")

            # 2. Other keys under [luau] are skipped by the core: warn, keep defaults, never fail.
            (target / "vise.ini").write_text(
                "[luau]\n"
                "tick_hz = 30\n"
                "max_scrpts = 4\n"
                "instruction_limit = 500000\n",
                encoding="utf-8",
            )
            res_ign = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_ign.returncode, 0, res_ign.stdout + res_ign.stderr)
            rep_ign = json.loads(res_ign.stdout)
            self.assertEqual(rep_ign["status"], "warnings")
            self.assertTrue(rep_ign["config"]["ok"])
            self.assertEqual(rep_ign["config"]["values"]["tick_hz"], 60)
            self.assertEqual(rep_ign["config"]["values"]["max_scripts"], 8)
            fixes = {
                c["id"].rsplit(".", 1)[-1]: c["fix"]
                for c in rep_ign["checks"]
                if c["id"].startswith("config.vise_ini.ignored_luau_key.")
            }
            self.assertEqual(set(fixes), {"tick_hz", "max_scrpts", "instruction_limit"})
            self.assertIn("under [vise]", fixes["tick_hz"])
            self.assertIn("'max_scripts'", fixes["max_scrpts"])
            self.assertIn("Remove 'instruction_limit'", fixes["instruction_limit"])

            # 3. Syntax errors under [luau] still fail, as core_config.cpp rejects them in any section.
            (target / "vise.ini").write_text("[luau]\nmax_scripts\n", encoding="utf-8")
            res_syn = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_syn.returncode, 1)
            self.assertFalse(json.loads(res_syn.stdout)["config"]["ok"])

    def test_install_force_config_backs_up_a_changed_vise_ini(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            install = ("install", "--target", str(target), "--bundle", str(win_zip))
            self.assertEqual(run_cli(*install).returncode, 0)
            self.assertEqual(list(target.glob("vise.ini.bak-*")), [])

            custom_ini = "[vise]\ntick_hz = 120\nenable_overlay = false\n"
            (target / "vise.ini").write_text(custom_ini, encoding="utf-8")

            # Dry run reports the backup without writing it.
            res_dry = run_cli(*install, "--force-config", "--dry-run", "--json")
            self.assertEqual(res_dry.returncode, 0, res_dry.stderr)
            self.assertIn("backup", [a["action"] for a in json.loads(res_dry.stdout)["actions"]])
            self.assertEqual(list(target.glob("vise.ini.bak-*")), [])

            res = run_cli(*install, "--force-config")
            self.assertEqual(res.returncode, 0, res.stderr)
            backups = list(target.glob("vise.ini.bak-*"))
            self.assertEqual(len(backups), 1)
            self.assertRegex(backups[0].name, r"^vise\.ini\.bak-\d{8}-\d{6}$")
            self.assertEqual(backups[0].read_text(encoding="utf-8"), custom_ini)
            self.assertIn(f"Previous vise.ini saved to {backups[0]}", res.stdout)
            self.assertNotEqual((target / "vise.ini").read_text(encoding="utf-8"), custom_ini)

            # vise.ini now matches the bundle default: nothing to back up.
            res_same = run_cli(*install, "--force-config", "--json")
            self.assertEqual(res_same.returncode, 0, res_same.stderr)
            self.assertIsNone(json.loads(res_same.stdout)["vise_ini_backup"])
            self.assertEqual(len(list(target.glob("vise.ini.bak-*"))), 1)

            # Each later change gets its own backup (a -N suffix within the same second).
            (target / "vise.ini").write_text(custom_ini, encoding="utf-8")
            self.assertEqual(run_cli(*install, "--force-config").returncode, 0)
            (target / "vise.ini").write_text(custom_ini, encoding="utf-8")
            self.assertEqual(run_cli(*install, "--force-config").returncode, 0)
            self.assertEqual(len(list(target.glob("vise.ini.bak-*"))), 3)

    def test_install_force_config_refuses_symlinked_vise_ini_before_any_backup(self) -> None:
        if not hasattr(os, "symlink"):
            self.skipTest("os.symlink not supported on this platform")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            target.mkdir()
            outside_ini = root / "outside_ini.txt"
            outside_ini.write_text("[vise]\ntick_hz = 120\n", encoding="utf-8")
            try:
                os.symlink(str(outside_ini), target / "vise.ini")
            except (OSError, NotImplementedError):
                self.skipTest("symlinks unavailable without elevated privileges on this platform")

            before = sorted(p.name for p in root.iterdir())
            install = ("install", "--target", str(target), "--bundle", str(win_zip), "--force-config")
            for extra in (("--dry-run", "--json"), ("--json",)):
                res = run_cli(*install, *extra)
                self.assertEqual(res.returncode, 2, res.stdout + res.stderr)
                self.assertIn("symlink", json.loads(res.stdout)["error"].lower())
                self.assertEqual(list(target.glob("vise.ini.bak-*")), [])
                self.assertEqual(sorted(p.name for p in root.iterdir()), before)
                self.assertEqual(outside_ini.read_text(encoding="utf-8"), "[vise]\ntick_hz = 120\n")

    def test_vise_ini_backup_never_replaces_a_backup_made_first(self) -> None:
        import importlib.util

        spec = importlib.util.spec_from_file_location("vise_manage_mod", str(CLI_PATH))
        assert spec is not None and spec.loader is not None
        mod = importlib.util.module_from_spec(spec)
        sys.modules["vise_manage_mod"] = mod
        spec.loader.exec_module(mod)

        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp)
            stamp = mod.time.strftime("%Y%m%d-%H%M%S")
            orig_strftime = mod.time.strftime
            mod.time.strftime = lambda _fmt: stamp
            try:
                base = target / f"vise.ini.bak-{stamp}"
                base.write_bytes(b"FIRST")

                # Without data: only the next free name, nothing written.
                self.assertEqual(mod._vise_ini_backup(target), target / f"{base.name}-2")
                self.assertFalse((target / f"{base.name}-2").exists())

                # Another install creates -2 between the free-name check and the write: the
                # exclusive create fails and the backup moves on to -3.
                real_open = open

                def racing_open(path, mode="r", *args, **kwargs):
                    if mode == "xb" and Path(path).name == f"{base.name}-2":
                        Path(path).write_bytes(b"RACED")
                    return real_open(path, mode, *args, **kwargs)

                mod.open = racing_open
                try:
                    made = mod._vise_ini_backup(target, b"MINE")
                finally:
                    del mod.open
                self.assertEqual(made, target / f"{base.name}-3")
                self.assertEqual(made.read_bytes(), b"MINE")
                self.assertEqual(base.read_bytes(), b"FIRST")
                self.assertEqual((target / f"{base.name}-2").read_bytes(), b"RACED")
            finally:
                mod.time.strftime = orig_strftime

    def test_lookup_suggests_close_native_names_when_nothing_matches(self) -> None:
        res = run_cli("lookup", "PLAYER_PED_IDD", "--json")
        self.assertEqual(res.returncode, 0, res.stderr)
        data = json.loads(res.stdout)
        self.assertEqual(data["total_matches"], 0)
        self.assertEqual(data["suggestions"][0], "PLAYER::PLAYER_PED_ID")

        res_ns = run_cli("lookup", "PLAYER::PLAYER_PED_IDD", "--json")
        self.assertEqual(json.loads(res_ns.stdout)["suggestions"][0], "PLAYER::PLAYER_PED_ID")

        res_tbl = run_cli("lookup", "PLAYER_PED_IDD")
        self.assertEqual(res_tbl.returncode, 0, res_tbl.stderr)
        self.assertIn("No matches found. Did you mean: PLAYER::PLAYER_PED_ID", res_tbl.stdout)

        # Matches and unrelated queries carry no suggestions.
        self.assertEqual(json.loads(run_cli("lookup", "PLAYER_PED_ID", "--json").stdout)["suggestions"], [])
        res_none = run_cli("lookup", "zzzzqqqq", "--json")
        self.assertEqual(json.loads(res_none.stdout)["suggestions"], [])
        self.assertNotIn("Did you mean", run_cli("lookup", "zzzzqqqq").stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
