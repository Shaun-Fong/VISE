#!/usr/bin/env python3
"""Comprehensive unittest suite for scripts/vise-luau-prof.py."""

from __future__ import annotations

import importlib.util
import io
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout


REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
PROF_PATH = REPO_ROOT / "scripts" / "vise-luau-prof.py"
NATIVES_PATH = REPO_ROOT / "profiles" / "natives.1.0.2.1.json"


def _load_prof_module():
    spec = importlib.util.spec_from_file_location("vise_luau_prof", PROF_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules["vise_luau_prof"] = mod
    spec.loader.exec_module(mod)
    return mod


prof = _load_prof_module()


class TestTokenizerAndLuauConstructs(unittest.TestCase):
    def test_strips_line_and_block_comments(self) -> None:
        src = """
        -- require("ghost_line_comment")
        --[[
            require("ghost_block_comment")
            vise.native.call("FAKE::COMMENTED_OUT", "->")
        ]]
        --[=[
            nested [[ still comment ]]
            vise.native.call("FAKE::LONG_COMMENT", "->")
        ]=]
        local ok = true
        """
        tokens = prof.tokenize_luau(src)
        values = [t.value for t in tokens]
        self.assertEqual(values, ["local", "ok", "=", "true"])

    def test_luau_if_expression_preserves_hot_block_depth(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = pathlib.Path(tmp) / "if_expr.luau"
            p.write_text(
                """
                vise.on_tick(function(dt: number)
                    local x = if dt > 0 then 1 else 0
                    local y = (if x == 1 then "a" else "b")
                    pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
                end)
                -- Outside on_tick: should NOT be hot
                pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
                """,
                encoding="utf-8",
            )
            cat = prof.load_native_catalog(NATIVES_PATH)
            sp = prof.analyze_script(p, "if_expr.luau", cat)
            self.assertEqual(len(sp.native_calls), 2)
            self.assertTrue(sp.native_calls[0].in_hot_context)
            self.assertIn("on_tick", sp.native_calls[0].hot_contexts)
            self.assertFalse(sp.native_calls[1].in_hot_context)


class TestBudgetPass(unittest.TestCase):
    def test_budget_statuses_and_exit_codes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            small = root / "small.luau"
            small.write_bytes(b"local a = 1\n" * 10)  # 120 B
            tight = root / "tight.luau"
            tight.write_bytes(b"x" * 950)  # 95% of 1000 B cap -> 5% headroom (tight)
            over = root / "over.luau"
            over.write_bytes(b"x" * 1050)  # > 1000 B cap

            # 1. Under cap + tight only (cap=1000, warn=10%): --budget exits 0, --budget --strict exits 1
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = prof.main([str(small), str(tight), "--budget", "--cap-bytes", "1000", "--warn-headroom", "10"])
            self.assertEqual(rc, 0)
            self.assertIn("[WARN]", buf.getvalue())

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc_strict = prof.main([
                    str(small), str(tight), "--budget", "--strict", "--cap-bytes", "1000", "--warn-headroom", "10"
                ])
            self.assertEqual(rc_strict, 1)

            # 2. --min-headroom enforcement fails when tight (5%) < 8%
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc_min = prof.main([
                    str(small), str(tight), "--budget", "--cap-bytes", "1000", "--min-headroom", "8"
                ])
            self.assertEqual(rc_min, 1)

            # 3. Over cap always exits 1 in --budget mode
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc_over = prof.main([str(over), "--budget", "--cap-bytes", "1000", "--json"])
            self.assertEqual(rc_over, 1)
            payload = json.loads(buf.getvalue())
            self.assertEqual(payload["scripts"][0]["budget"]["status"], "over_budget")
            self.assertEqual(payload["scripts"][0]["budget"]["headroom_bytes"], -50)


class TestNativeAndHotspotPass(unittest.TestCase):
    def test_native_resolution_and_hotspots(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = pathlib.Path(tmp) / "hot.luau"
            p.write_text(
                """
                type HudStyle = { alpha: number, scale: number }
                local PED_HASH = "0xAF7AB7A9697D509F" -- MISC::SET_TIME_SCALE
                local resolved = vise.native.resolve("PLAYER::PLAYER_PED_ID")

                local function cold_helper()
                    local b = buffer.create(16)
                    local s = string.format("%d", 1)
                    local t = { 1, 2, 3 }
                    pcall(vise.native.call, "VISE::_SET_TEXT_LABEL", "u32,buf->b", 123, b)
                end

                vise.on_tick(function(dt: number)
                    local h = vise.native.resolve("ENTITY::GET_ENTITY_COORDS")
                    pcall(vise.native.call, PED_HASH, "f32->", 1.0)
                    for i = 1, 5 do
                        local b = buffer.create(32)
                        local msg = string.format("tick %d", i)
                        local row = { idx = i, label = msg }
                        pcall(
                            vise.native.call,
                            "PLAYER::PLAYER_PED_ID",
                            "->h"
                        )
                    end
                    -- dynamic call should be marked dynamic, not unknown
                    pcall(vise.native.call, entry.hash, "->")
                    -- genuinely unknown native should be marked unknown
                    pcall(vise.native.call, "FAKE::DOES_NOT_EXIST", "->")
                end)
                """,
                encoding="utf-8",
            )
            report = prof.profile_paths([p], natives_path=NATIVES_PATH)
            sp = report.scripts[0]

            # Resolution checks
            by_raw = {c.raw_target: c for c in sp.native_calls}
            self.assertEqual(by_raw["VISE::_SET_TEXT_LABEL"].resolution, "vise_builtin")
            self.assertEqual(by_raw["PED_HASH"].resolution, "profile")
            self.assertEqual(by_raw["PED_HASH"].resolved_name, "MISC::SET_TIME_SCALE")
            self.assertEqual(by_raw["PLAYER::PLAYER_PED_ID"].resolution, "profile")
            self.assertIn("for", by_raw["PLAYER::PLAYER_PED_ID"].hot_contexts)
            self.assertIn("on_tick", by_raw["PLAYER::PLAYER_PED_ID"].hot_contexts)
            self.assertEqual(by_raw["entry..."].resolution, "dynamic")
            self.assertEqual(by_raw["FAKE::DOES_NOT_EXIST"].resolution, "unknown")

            # Hot resolve flagged
            self.assertEqual(len(sp.hot_resolves), 1)
            self.assertEqual(sp.hot_resolves[0].raw_target, "ENTITY::GET_ENTITY_COORDS")

            # Allocations inside hot loop detected; cold helper & type annotation ignored
            ac = sp.alloc_counts()
            self.assertEqual(ac["buffer.create"], 1)
            self.assertEqual(ac["string.format"], 1)
            self.assertEqual(ac["table_alloc"], 1)

            # Error for unknown native, warnings for hot-resolve and hot-alloc
            err_checks = {e["check"] for e in report.errors}
            warn_checks = {w["check"] for w in report.warnings}
            self.assertIn("native", err_checks)
            self.assertIn("hot-resolve", warn_checks)
            self.assertIn("hot-alloc", warn_checks)


class TestDependencyGraphAndCycles(unittest.TestCase):
    def test_cycle_and_missing_module_detection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            lib = root / "lib"
            lib.mkdir()
            (lib / "a.luau").write_text('local B = require("b")\nreturn {}\n', encoding="utf-8")
            (lib / "b.luau").write_text('local C = require("c")\nreturn {}\n', encoding="utf-8")
            (lib / "c.luau").write_text('local A = require("a")\nreturn {}\n', encoding="utf-8")
            (root / "main.luau").write_text(
                'local A = require("a")\nlocal Ghost = require("does_not_exist")\n',
                encoding="utf-8",
            )

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = prof.main([str(root), "--graph", "--json"])
            self.assertEqual(rc, 1)

            data = json.loads(buf.getvalue())
            graph = data["graph"]
            self.assertEqual(len(graph["cycles"]), 1)
            self.assertEqual(
                graph["cycles"][0],
                ["lib/a.luau", "lib/b.luau", "lib/c.luau", "lib/a.luau"],
            )
            self.assertEqual(len(graph["missing_modules"]), 1)
            self.assertEqual(graph["missing_modules"][0]["module"], "does_not_exist")
            self.assertIn("lib/a.luau", graph["edges"]["main.luau"])

            # Readable tree mode also mentions [CYCLE] and [MISSING]
            tree_buf = io.StringIO()
            with redirect_stdout(tree_buf):
                rc_tree = prof.main([str(root), "--graph"])
            self.assertEqual(rc_tree, 1)
            tree_out = tree_buf.getvalue()
            self.assertIn("[CYCLE]", tree_out)
            self.assertIn("[MISSING", tree_out)

    def test_self_cycle_detection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            lib = root / "lib"
            lib.mkdir()
            (lib / "self_loop.luau").write_text('local S = require("self_loop")\nreturn {}\n', encoding="utf-8")
            report = prof.profile_paths([root], natives_path=NATIVES_PATH)
            self.assertEqual(report.graph.cycles, [["lib/self_loop.luau", "lib/self_loop.luau"]])


class TestUnloadHygienePass(unittest.TestCase):
    def test_mutators_without_unload_penalized(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = pathlib.Path(tmp) / "dirty.luau"
            p.write_text(
                """
                pcall(vise.native.call, "MISC::SET_TIME_SCALE", "f32->", 0.5)
                pcall(vise.native.call, "CLOCK::PAUSE_CLOCK", "b->", true)
                pcall(vise.native.call, "PLAYER::SET_PLAYER_INVINCIBLE", "i32,b->", 0, true)
                Prompt.at(0, 0, 0, "Hi")
                ListMenu.open({}, {})
                """,
                encoding="utf-8",
            )
            report = prof.profile_paths([p], natives_path=NATIVES_PATH)
            h = report.scripts[0].hygiene
            self.assertEqual(h.status, "missing_unload_handler")
            self.assertFalse(h.has_on_unload)
            self.assertEqual(h.score, 0)
            self.assertEqual(
                set(h.distinct_mutators),
                {"SET_TIME_SCALE", "PAUSE_CLOCK", "SET_PLAYER_INVINCIBLE", "Prompt.at", "ListMenu.open"},
            )
            # --strict fails on missing_unload_handler
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = prof.main([str(p), "--strict"])
            self.assertEqual(rc, 1)

    def test_mutators_with_direct_and_cast_on_unload_score_100(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p1 = pathlib.Path(tmp) / "clean_direct.luau"
            p1.write_text(
                """
                pcall(vise.native.call, "MISC::SET_TIME_SCALE", "f32->", 0.5)
                vise.on_unload(function()
                    pcall(vise.native.call, "MISC::SET_TIME_SCALE", "f32->", 1.0)
                end)
                """,
                encoding="utf-8",
            )
            p2 = pathlib.Path(tmp) / "clean_cast.luau"
            p2.write_text(
                """
                Prompt.on(veh, "Use", 0, 0, 1)
                local unload_reg = (vise :: any).on_unload
                if type(unload_reg) == "function" then
                    pcall(unload_reg, function() end)
                end
                """,
                encoding="utf-8",
            )
            p3 = pathlib.Path(tmp) / "lib_def_only.luau"
            p3.write_text(
                """
                local Prompt = {}
                function Prompt.at(x, y, z, text) return 1 end
                function Prompt.on(ent, text) return 2 end
                return Prompt
                """,
                encoding="utf-8",
            )
            report = prof.profile_paths([p1, p2, p3], natives_path=NATIVES_PATH)
            for sp in report.scripts:
                self.assertEqual(sp.hygiene.score, 100, msg=sp.path)
                self.assertEqual(sp.hygiene.status, "clean", msg=sp.path)


class TestLiveRepoSmokeRun(unittest.TestCase):
    def test_live_scripts_directory_cli_json(self) -> None:
        proc = subprocess.run(
            [sys.executable, str(PROF_PATH), str(REPO_ROOT / "scripts"), "--json"],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, msg=f"stderr: {proc.stderr}\nstdout: {proc.stdout[:500]}")
        data = json.loads(proc.stdout)
        self.assertEqual(data["schema"], "vise.luau_prof.v1")
        self.assertEqual(data["natives_build"], "1.0.2.1")
        self.assertGreaterEqual(data["natives_catalog_size"], 6000)

        summary = data["summary"]
        self.assertGreaterEqual(summary["scripts_scanned"], 35)
        self.assertEqual(summary["over_budget_count"], 0)
        self.assertEqual(summary["unknown_natives"], 0)
        self.assertEqual(summary["require_cycles"], 0)
        self.assertEqual(summary["missing_modules"], 0)
        self.assertEqual(summary["error_count"], 0)

        by_path = {s["path"]: s for s in data["scripts"]}
        self.assertIn("lib/vise_helpers.luau", by_path)
        self.assertEqual(by_path["lib/vise_helpers.luau"]["budget"]["status"], "ok")
        self.assertLessEqual(by_path["lib/vise_helpers.luau"]["budget"]["size_bytes"], 262144)
        self.assertIn("examples/gravity_sandbox.luau", by_path)
        self.assertTrue(by_path["examples/gravity_sandbox.luau"]["hygiene"]["has_on_unload"])
        self.assertEqual(by_path["examples/gravity_sandbox.luau"]["hygiene"]["score"], 100)


if __name__ == "__main__":
    unittest.main(verbosity=2)
