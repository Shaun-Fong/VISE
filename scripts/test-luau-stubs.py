#!/usr/bin/env python3
"""Unit tests for scripts/sync-luau-stubs.py."""

from __future__ import annotations

import importlib.util
import io
import json
import pathlib
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout


REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT_PATH = REPO_ROOT / "scripts" / "sync-luau-stubs.py"


def _load_module():
    spec = importlib.util.spec_from_file_location("sync_luau_stubs", SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    import sys

    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


MOD = _load_module()


MINIMAL_PLUGIN_CPP = r"""
uint32_t parse_ui_color_target(lua_State* vm, int idx)
{
    if (key == "window_bg") return 0;
    if (key == "text") return 1;
    return 0;
}

int Script::install_api(lua_State* vm)
{
    lua_pushnil(vm);
    lua_setglobal(vm, "print");

    lua_createtable(vm, 0, 4);
    lua_pushcfunction(vm, log, "vise.log");
    lua_setfield(vm, -2, "log");
    lua_pushcfunction(vm, wait, "WAIT");
    lua_pushvalue(vm, -1);
    lua_setglobal(vm, "WAIT");
    lua_setfield(vm, -2, "wait");
    lua_pushcfunction(vm, mm3_64, "vise.mm3_64");
    lua_setfield(vm, -2, "mm3_64");

    lua_createtable(vm, 0, 2);
    lua_pushcfunction(vm, timer_after, "vise.timer.after");
    lua_setfield(vm, -2, "after");
    lua_pushcfunction(vm, timer_cancel, "vise.timer.cancel");
    lua_setfield(vm, -2, "cancel");
    lua_setreadonly(vm, -1, true);
    lua_setfield(vm, -2, "timer");

    lua_setreadonly(vm, -1, true);
    lua_setglobal(vm, "vise");
    return 0;
}

int Script::version(lua_State* vm)
{
    lua_createtable(vm, 0, 2);
    lua_pushstring(vm, "0.2.0");
    lua_setfield(vm, -2, "version");
    lua_pushnumber(vm, 1);
    lua_setfield(vm, -2, "abi_major");
    return 1;
}

int Script::stats(lua_State* vm)
{
    lua_createtable(vm, 0, 2);
    lua_pushnumber(vm, 0);
    lua_setfield(vm, -2, "ticks");
    lua_pushnumber(vm, 0);
    lua_setfield(vm, -2, "active_timers");
    return 1;
}

int Script::ui_window(lua_State* vm)
{
    x = read_opt_table_float(vm, 3, "x", x);
    if (read_opt_table_bool(vm, 3, "no_title")) {}
    has_bg = read_opt_bg_color(vm, 3, bg);
    return 0;
}
"""

MINIMAL_INPUT_KEYS_CPP = r"""
constexpr std::array<KeyNameEntry, 2> kNamedKeys{{
    {"SPACE", 0x20},
    {"ENTER", 0x0D},
}};
constexpr std::array<KeyNameEntry, 1> kExtraPunctuation{{
    {"SLASH", 0xBF},
}};
"""

MINIMAL_NATIVES_JSON = json.dumps(
    {
        "schema": "vise.native_map.v1",
        "build": "1.0.2.1",
        "natives": [
            {"hash": "0x0000000000000001", "name": "PLAYER::PLAYER_PED_ID", "rva": "0x1000"},
            {"hash": "0x0000000000000002", "name": "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE", "rva": "0x2000"},
        ],
    }
)

MINIMAL_VISE_D_LUAU = """
type ViseNative_PLAYER =
    | "PLAYER::PLAYER_PED_ID"

type ViseKnownNativeName =
    | ViseNative_PLAYER

type ViseUiColorTarget =
    | "window_bg"
    | "text"
    | number

type ViseUiWindowOptions = {
    x: number?,
    no_title: boolean?,
    bg: any?,
}

type ViseKeyCode =
    | number
    | "SPACE" | "ENTER" | "SLASH"
    | string

type ViseTimerApi = {
    after: (delay_ms: number, fn: () -> ()) -> number,
    cancel: (timer_id: number) -> boolean,
}

type ViseVersionInfo = {
    version: string,
    abi_major: number,
}

type ViseRuntimeStats = {
    ticks: number,
    active_timers: number,
}

type ViseApi = {
    log: (message: string) -> (),
    wait: (ms: number) -> (),
    mm3_64: (text: string) -> string,
    timer: ViseTimerApi,
}

declare function WAIT(ms: number): ()
declare vise: ViseApi
"""

MINIMAL_SNIPPETS_JSON = json.dumps(
    {
        "Demo Snippet": {
            "scope": "luau",
            "prefix": ["vise-demo"],
            "body": [
                'local h = vise.mm3_64("banshee")',
                'vise.timer.after(500, function() vise.log(h) end)',
                '-- "PLAYER::PLAYER_PED_ID"',
            ],
        }
    }
)


class TestSyncLuauStubs(unittest.TestCase):
    def _write_fixture(
        self,
        tmp: pathlib.Path,
        *,
        plugin_cpp: str = MINIMAL_PLUGIN_CPP,
        input_keys_cpp: str = MINIMAL_INPUT_KEYS_CPP,
        natives_json: str = MINIMAL_NATIVES_JSON,
        vise_d_luau: str = MINIMAL_VISE_D_LUAU,
        snippets_json: str = MINIMAL_SNIPPETS_JSON,
    ) -> dict[str, pathlib.Path]:
        paths = {
            "plugin_cpp": tmp / "plugin.cpp",
            "input_keys_cpp": tmp / "input_keys.cpp",
            "natives_json": tmp / "natives.json",
            "vise_d_luau": tmp / "vise.d.luau",
            "snippets_json": tmp / "snippets.json",
        }
        paths["plugin_cpp"].write_text(plugin_cpp, encoding="utf-8")
        paths["input_keys_cpp"].write_text(input_keys_cpp, encoding="utf-8")
        paths["natives_json"].write_text(natives_json, encoding="utf-8")
        paths["vise_d_luau"].write_text(vise_d_luau, encoding="utf-8")
        paths["snippets_json"].write_text(snippets_json, encoding="utf-8")
        return paths

    def test_live_repository_passes_check(self) -> None:
        report = MOD.audit_luau_stubs(
            plugin_cpp=MOD.DEFAULT_PLUGIN_CPP,
            vise_d_luau=MOD.DEFAULT_VISE_D_LUAU,
            natives_json=MOD.DEFAULT_NATIVES_JSON,
            input_keys_cpp=MOD.DEFAULT_INPUT_KEYS_CPP,
            snippets_json=MOD.DEFAULT_SNIPPETS_JSON,
            vscode_dir=MOD.DEFAULT_VSCODE_DIR,
            create_mod_sh=MOD.DEFAULT_CREATE_MOD_SH,
            create_mod_ps1=MOD.DEFAULT_CREATE_MOD_PS1,
            core_config_cpp=MOD.DEFAULT_CORE_CONFIG_CPP,
            luau_config_hpp=MOD.DEFAULT_LUAU_CONFIG_HPP,
        )
        self.assertEqual(report.errors, [], msg=str(report.errors))
        self.assertGreaterEqual(report.runtime_vise_count, 90)
        self.assertEqual(report.runtime_vise_count, report.stub_vise_count)
        self.assertGreaterEqual(report.stub_native_count, 6829)
        self.assertEqual(report.stub_native_count, report.catalog_native_count)
        self.assertGreaterEqual(report.snippets_checked, 19)

    def test_extract_plugin_exports_minimal(self) -> None:
        exports = MOD.extract_plugin_exports(MINIMAL_PLUGIN_CPP)
        self.assertEqual(exports.globals_funcs, {"WAIT"})
        self.assertEqual(exports.top_level_funcs, {"log", "wait", "mm3_64"})
        self.assertEqual(exports.namespaces, {"timer": {"after", "cancel"}})
        self.assertEqual(exports.version_fields, {"version", "abi_major"})
        self.assertEqual(exports.stats_fields, {"ticks", "active_timers"})
        self.assertEqual(exports.ui_color_targets, {"window_bg", "text"})
        self.assertEqual(exports.ui_window_options, {"x", "no_title", "bg"})

    def test_clean_fixture_passes(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td))
            report = MOD.audit_luau_stubs(**p)
            self.assertEqual(report.errors, [])
            self.assertEqual(report.runtime_vise_count, 5)
            self.assertEqual(report.stub_vise_count, 5)

    def test_detects_missing_runtime_api_in_stub(self) -> None:
        broken_stub = MINIMAL_VISE_D_LUAU.replace("    mm3_64: (text: string) -> string,\n", "")
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), vise_d_luau=broken_stub)
            report = MOD.audit_luau_stubs(**p)
            cats = [i.category for i in report.errors]
            msgs = "\n".join(i.message for i in report.errors)
            self.assertIn("api_missing", cats)
            self.assertIn("vise.mm3_64", msgs)

    def test_detects_extra_stale_api_in_stub(self) -> None:
        stale_stub = MINIMAL_VISE_D_LUAU.replace(
            "    cancel: (timer_id: number) -> boolean,\n",
            "    cancel: (timer_id: number) -> boolean,\n    pause: (timer_id: number) -> boolean,\n",
        )
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), vise_d_luau=stale_stub)
            report = MOD.audit_luau_stubs(**p)
            cats = [i.category for i in report.errors]
            msgs = "\n".join(i.message for i in report.errors)
            self.assertIn("api_extra", cats)
            self.assertIn("vise.timer.pause", msgs)

    def test_detects_missing_stats_field(self) -> None:
        broken_stub = MINIMAL_VISE_D_LUAU.replace("    active_timers: number,\n", "")
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), vise_d_luau=broken_stub)
            report = MOD.audit_luau_stubs(**p)
            self.assertTrue(
                any(i.category == "type_drift" and "active_timers" in i.message for i in report.errors)
            )

    def test_detects_missing_key_code(self) -> None:
        broken_stub = MINIMAL_VISE_D_LUAU.replace(' | "SLASH"', "")
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), vise_d_luau=broken_stub)
            report = MOD.audit_luau_stubs(**p)
            self.assertTrue(
                any(i.category == "key_codes" and "SLASH" in i.message for i in report.errors)
            )

    def test_detects_unknown_native_in_stub(self) -> None:
        broken_stub = MINIMAL_VISE_D_LUAU.replace(
            '    | "PLAYER::PLAYER_PED_ID"',
            '    | "PLAYER::PLAYER_PED_ID"\n    | "PLAYER::FAKE_NATIVE_123"',
        )
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), vise_d_luau=broken_stub)
            report = MOD.audit_luau_stubs(**p)
            self.assertTrue(
                any(i.category == "native_unknown" and "PLAYER::FAKE_NATIVE_123" in i.message for i in report.errors)
            )

    def test_detects_duplicate_native_and_unwired_namespace(self) -> None:
        broken_stub = MINIMAL_VISE_D_LUAU.replace(
            '    | "PLAYER::PLAYER_PED_ID"',
            '    | "PLAYER::PLAYER_PED_ID"\n    | "PLAYER::PLAYER_PED_ID"\n\ntype ViseNative_WATER =\n    | "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE"',
        )
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), vise_d_luau=broken_stub)
            report = MOD.audit_luau_stubs(**p)
            self.assertTrue(any(i.category == "native_duplicate" for i in report.errors))
            self.assertTrue(any(i.category == "native_union" and "ViseNative_WATER" in i.message for i in report.errors))

    def test_detects_bad_snippet_api_and_native(self) -> None:
        bad_snippets = json.dumps(
            {
                "Bad Snippet": {
                    "scope": "luau",
                    "prefix": ["bad"],
                    "body": [
                        "vise.timer.does_not_exist()",
                        'pcall(vise.native.call, "PLAYER::NO_SUCH_NATIVE", "->")',
                    ],
                }
            }
        )
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), snippets_json=bad_snippets)
            report = MOD.audit_luau_stubs(**p)
            cats = {i.category for i in report.errors}
            self.assertIn("snippet_api", cats)
            self.assertIn("snippet_native", cats)

    def test_cli_json_and_namespace_ref_generation(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = pathlib.Path(td)
            p = self._write_fixture(tmp)
            ns_out = tmp / "vise_namespaces.d.luau"

            out_buf = io.StringIO()
            err_buf = io.StringIO()
            with redirect_stdout(out_buf), redirect_stderr(err_buf):
                rc = MOD.main(
                    [
                        "--check",
                        "--json",
                        "--write-namespace-ref",
                        str(ns_out),
                        "--plugin-cpp",
                        str(p["plugin_cpp"]),
                        "--input-keys-cpp",
                        str(p["input_keys_cpp"]),
                        "--natives-json",
                        str(p["natives_json"]),
                        "--vise-d-luau",
                        str(p["vise_d_luau"]),
                        "--snippets-json",
                        str(p["snippets_json"]),
                        "--vscode-dir",
                        str(tmp / "no_vscode"),
                    ]
                )
            self.assertEqual(rc, 0, msg=err_buf.getvalue())
            payload = json.loads(out_buf.getvalue())
            self.assertTrue(payload["ok"])
            self.assertEqual(payload["error_count"], 0)

            ns_text = ns_out.read_text(encoding="utf-8")
            self.assertIn("export type ViseNativeNamespace =", ns_text)
            self.assertIn('| "PLAYER" -- 1 natives', ns_text)
            self.assertIn('| "WATER" -- 1 natives', ns_text)


    def test_detects_extra_stale_key_code(self) -> None:
        stale_stub = MINIMAL_VISE_D_LUAU.replace(' | "SLASH"', ' | "SLASH" | "BOGUS_KEY"')
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), vise_d_luau=stale_stub)
            report = MOD.audit_luau_stubs(**p)
            self.assertTrue(
                any(i.category == "key_codes" and "BOGUS_KEY" in i.message for i in report.errors)
            )

    def test_detects_missing_single_char_symbol_in_keycode(self) -> None:
        keys_with_switch = (
            MINIMAL_INPUT_KEYS_CPP
            + r"""
int resolve(char ch) {
    switch (ch) {
    case '-': return 0xBD;
    case '\\': return 0xDC;
    default: return -1;
    }
}
"""
        )
        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(pathlib.Path(td), input_keys_cpp=keys_with_switch)
            report = MOD.audit_luau_stubs(**p)
            self.assertTrue(
                any(i.category == "key_codes" and "missing" in i.message for i in report.errors)
            )

    def test_detects_broken_vscode_tasks_and_schema_and_scaffolder_drift(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = pathlib.Path(td)
            p = self._write_fixture(tmp)
            vdir = tmp / "vscode"
            vdir.mkdir()
            (vdir / "settings.recommended.json").write_text(
                json.dumps(
                    {
                        "files.associations": {"*.luau": "luau"},
                        "luau-lsp.types.definitionFiles": ["sdk/luau/vise.d.luau"],
                        "luau-lsp.inlayHints.functionReturnTypes": True,
                    }
                ),
                encoding="utf-8",
            )
            (vdir / "tasks.json").write_text(
                json.dumps(
                    {
                        "version": "2.0.0",
                        "tasks": [
                            {
                                "label": "Run Demo",
                                "command": "${workspaceFolder}/build/vise-offline-demo.exe",
                                "args": ["--scripts-dir", "${workspaceFolder}/scripts"],
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )
            (vdir / "vise.ini.schema.json").write_text(
                json.dumps(
                    {
                        "properties": {
                            "vise": {
                                "properties": {
                                    "tick_hz": {"type": "integer", "minimum": 1, "maximum": 120},
                                }
                            }
                        }
                    }
                ),
                encoding="utf-8",
            )
            (vdir / "vise-cpp.code-snippets").write_text(
                json.dumps(
                    {
                        "Bad C++": {
                            "body": ["inv.try_call<int>(vise::natives::PLAYER::NOT_A_REAL_NATIVE);"]
                        }
                    }
                ),
                encoding="utf-8",
            )
            sh_file = tmp / "create-vise-mod.sh"
            sh_file.write_text(
                'cat <<EOF > "${TARGET_DIR}/.vscode/settings.json"\n'
                '{"files.associations": {"*.luau": "luau"}, "luau-lsp.types.definitionFiles": ["x"]}\nEOF\n',
                encoding="utf-8",
            )
            core_cpp = tmp / "core_config.cpp"
            core_cpp.write_text("constexpr uint32_t min_tick_hz = 1u;\nconstexpr uint32_t max_tick_hz = 240u;\n", encoding="utf-8")

            report = MOD.audit_luau_stubs(
                **p,
                vscode_dir=vdir,
                create_mod_sh=sh_file,
                core_config_cpp=core_cpp,
            )
            cats = {i.category for i in report.errors}
            self.assertIn("vscode_tasks", cats)
            self.assertIn("vscode_schema", cats)
            self.assertIn("scaffolder_vscode", cats)
            self.assertIn("cpp_snippet_native", cats)

    def test_nested_gameui_subtable_extraction_and_drift_detection(self) -> None:
        plugin_with_nested = (
            MINIMAL_PLUGIN_CPP
            + r"""
bool read_gameui_kind(lua_State* vm, int idx) {
    static constexpr struct { const char* name; int value; } kKinds[] = {
        {"tip", VISE_GAMEUI_NOTICE_TIP},
        {"toast", VISE_GAMEUI_NOTICE_TOAST},
    };
    return false;
}
"""
        ).replace(
            '    lua_setreadonly(vm, -1, true);\n    lua_setglobal(vm, "vise");',
            """    lua_createtable(vm, 0, 2);
    lua_pushcfunction(vm, gameui_notice, "vise.gameui.notice");
    lua_setfield(vm, -2, "notice");
    lua_createtable(vm, 0, 1);
    lua_pushcfunction(vm, gameui_phone_app_add, "vise.gameui.phone.app_add");
    lua_setfield(vm, -2, "app_add");
    lua_setreadonly(vm, -1, true);
    lua_setfield(vm, -2, "phone");
    lua_setreadonly(vm, -1, true);
    lua_setfield(vm, -2, "gameui");

    lua_setreadonly(vm, -1, true);
    lua_setglobal(vm, "vise");""",
        )
        stub_with_nested = MINIMAL_VISE_D_LUAU.replace(
            "type ViseTimerApi = {",
            """type ViseGameUiNoticeKind =
    | "tip"
    | "toast"
    | number

type ViseGameUiPhoneApi = {
    app_add: (id: string, label: string?) -> (number | boolean, string?),
}

type ViseGameUiApi = {
    notice: (kind: ViseGameUiNoticeKind, title: string, body: string) -> (number | boolean, string?),
    phone: ViseGameUiPhoneApi,
}

type ViseTimerApi = {""",
        ).replace(
            "    timer: ViseTimerApi,",
            "    timer: ViseTimerApi,\n    gameui: ViseGameUiApi,",
        )
        snippets_with_nested = json.dumps(
            {
                "GameUI Snippet": {
                    "scope": "luau",
                    "prefix": ["vise-gui"],
                    "body": [
                        'vise.gameui.notice("tip", "T", "B")',
                        'vise.gameui.phone.app_add("demo", "Demo")',
                        '-- "VISE::_ADD_TEXT_MESSAGE"',
                    ],
                }
            }
        )

        with tempfile.TemporaryDirectory() as td:
            p = self._write_fixture(
                pathlib.Path(td),
                plugin_cpp=plugin_with_nested,
                vise_d_luau=stub_with_nested,
                snippets_json=snippets_with_nested,
            )
            report = MOD.audit_luau_stubs(**p)
            self.assertEqual(report.errors, [], msg=str(report.errors))
            self.assertEqual(report.runtime_vise_count, 7)
            self.assertEqual(report.stub_vise_count, 7)

            # Missing nested export and drifted notice kind are caught.
            broken_stub = stub_with_nested.replace(
                '    | "toast"\n', ""
            ).replace(
                "    app_add: (id: string, label: string?) -> (number | boolean, string?),\n",
                "",
            )
            p["vise_d_luau"].write_text(broken_stub, encoding="utf-8")
            bad_report = MOD.audit_luau_stubs(**p)
            msgs = "\n".join(i.message for i in bad_report.errors)
            self.assertIn("vise.gameui.phone.app_add", msgs)
            self.assertIn("ViseGameUiNoticeKind", msgs)

            # Bad 3-level snippet API is caught.
            p["vise_d_luau"].write_text(stub_with_nested, encoding="utf-8")
            p["snippets_json"].write_text(
                json.dumps(
                    {
                        "Bad Nested": {
                            "scope": "luau",
                            "prefix": ["bad-nested"],
                            "body": ['vise.gameui.phone.nonexistent("x")'],
                        }
                    }
                ),
                encoding="utf-8",
            )
            snip_report = MOD.audit_luau_stubs(**p)
            self.assertTrue(
                any(i.category == "snippet_api" and "vise.gameui.phone.nonexistent" in i.message for i in snip_report.errors)
            )

    def test_detects_luau_section_drift_in_vise_ini_schema(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = pathlib.Path(td)
            p = self._write_fixture(tmp)
            vdir = tmp / "vscode"
            vdir.mkdir()
            luau_hpp = tmp / "luau_config.hpp"
            luau_hpp.write_text(
                "constexpr std::size_t min_max_scripts = 1;\n"
                "constexpr std::size_t upper_max_scripts = 64;\n"
                "constexpr std::size_t min_max_source_bytes = 4096;\n"
                "constexpr std::size_t upper_max_source_bytes = 1048576;\n"
                "constexpr std::size_t min_max_storage_bytes = 4096;\n"
                "constexpr std::size_t upper_max_storage_bytes = 1048576;\n",
                encoding="utf-8",
            )
            (vdir / "vise.ini.schema.json").write_text(
                json.dumps(
                    {
                        "properties": {
                            "vise": {"properties": {}},
                            "luau": {
                                "properties": {
                                    "max_scripts": {"type": "integer", "minimum": 1, "maximum": 32},
                                    "max_source_bytes": {"type": "integer", "minimum": 4096, "maximum": 1048576},
                                }
                            },
                        }
                    }
                ),
                encoding="utf-8",
            )
            report = MOD.audit_luau_stubs(**p, vscode_dir=vdir, luau_config_hpp=luau_hpp)
            schema_msgs = [i.message for i in report.errors if i.category == "vscode_schema"]
            self.assertTrue(any("max_scripts" in m and "32" in m for m in schema_msgs), msg=schema_msgs)
            self.assertTrue(any("max_storage_bytes" in m for m in schema_msgs), msg=schema_msgs)


if __name__ == "__main__":
    unittest.main()
