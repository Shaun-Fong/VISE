#!/usr/bin/env python3
"""Unit tests for scripts/validate-luau-scripts.py (pure Python stdlib unittest)."""

from __future__ import annotations

import importlib.util
import io
import json
import pathlib
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout


REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
VALIDATOR_PATH = REPO_ROOT / "scripts" / "validate-luau-scripts.py"


def load_validator_module():
    spec = importlib.util.spec_from_file_location("validate_luau_scripts", VALIDATOR_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    import sys

    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


validator = load_validator_module()


class ValidateLuauScriptsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.catalog = validator.load_catalog(
            validator.DEFAULT_NATIVES_PATH,
            validator.DEFAULT_PATCHES_PATH,
        )

    def _validate(self, source: str, label: str = "test.luau"):
        return validator.validate_source(source, label, self.catalog)

    def test_valid_names_and_verified_hashes_pass_cleanly(self) -> None:
        src = """
        -- Valid 1.0.2.1 script using both canonical names and verified 64-bit hashes.
        local HASH_CLOCK_HOURS = "0x3D4E6E6637D30DF7"
        local KNOWN_MODEL_HASHES = {
            banshee = "0x4892BE1F9E76DE37",
            cheetah2 = "0xA7F6AF9F0637077C",
        }
        vise.on_tick(function()
            if not vise.native.available() then return end
            local ok, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
            if ok and vise.native.handle_valid(ped) then
                local _ok2, x, y, z = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
                pcall(vise.native.call, "STREAMING::REQUEST_MODEL", "u64->", "0x4892BE1F9E76DE37")
                pcall(vise.native.call, HASH_CLOCK_HOURS, "->i32")
            end
        end)
        """
        diags, hashes_checked, names_checked = self._validate(src)
        self.assertEqual(diags, [])
        self.assertEqual(hashes_checked, 1)
        self.assertEqual(names_checked, 3)

    def test_vise_natives_pass_by_name_with_their_signatures(self) -> None:
        src = """
        local HINT_NATIVE = "VISE::_SHOW_HINT"
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", title, body, 5, 0, 0, 0, 0)
            pcall(vise.native.call, "VISE::_SET_INTERACTION_PROMPT_TEXT", "i32,buf->", id, text)
            pcall(vise.native.call, "VISE::_SET_INTERACTION_PROMPT_TEXT", "i32,buffer->", id, text)
            pcall(vise.native.call, "VISE::_SET_TEXT_LABEL", "u32,buf->b", label, words)
            pcall(vise.native.call, "VISE::_CLEAR_TEXT_LABEL", "u32->bool", label)
            pcall(vise.native.resolve, "VISE::_SHOW_HINT")
            -- Text arguments take a Luau string through `str` in place of a `buf`.
            pcall(vise.native.call, "VISE::_SHOW_HINT", "str,string,f32,u32,u32,u32,u32->i32", "Title", "Body", 5, 0, 0, 0, 0)
            pcall(vise.native.call, "VISE::_SET_TEXT_LABEL", "u32,str->b", label, "Order")
            pcall(vise.native.call, "VISE::_ADD_TEXT_MESSAGE", "u32->b", message)
            pcall(vise.native.call, "VISE::_LOAD_OUTFIT_COLLECTION", "i32->bool", collection)
            pcall(vise.native.call, "VISE::_CREATE_VEHICLE", "u64,vec3,f32->i32", model, x, y, z, heading)
            pcall(vise.native.call, "VISE::_SET_TIMECYCLE_VAR_OVERRIDE", "u32,f32->bool", var, 0)
            pcall(vise.native.call, "VISE::_CLEAR_TIMECYCLE_VAR_OVERRIDE", "u32->b", var)
            pcall(vise.native.call, "VISE::_GET_TIMECYCLE_VAR", "u32->f32", var)
        end)
        """
        diags, _, names_checked = self._validate(src)
        self.assertEqual(diags, [])
        self.assertEqual(names_checked, 15)

    def test_vise_natives_flag_wrong_signature_and_unknown_name(self) -> None:
        src = """
        local HINT_NATIVE = "VISE::_SHOW_HINTS"
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_SET_INTERACTION_PROMPT_TEXT", "i32,i32->", id, text)
            pcall(vise.native.call, "VISE::_SET_PROMPT_TEXT", "i32,buf->", id, text)
            pcall(vise.native.call, "VISE::_SET_TEXT_LABEL", "u32,buf->", label, words)
            pcall(vise.native.call, "VISE::_CLEAR_TEXT_LABEL", "str->b", "Order")
            pcall(vise.native.call, "VISE::_LOAD_OUTFIT_COLLECTION", "u64->b", collection)
            pcall(vise.native.call, "VISE::_CREATE_VEHICLE", "u64,f32,f32,f32,f32->b", model, x, y, z, heading)
            pcall(vise.native.call, "VISE::_SET_TIMECYCLE_VAR_OVERRIDE", "u32,f32->", var, 0)
        end)
        """
        diags, _, _ = self._validate(src)
        self.assertEqual(
            [(d.rule, d.native) for d in diags],
            [
                ("unknown-native-name", "VISE::_SHOW_HINTS"),
                ("vise-native-signature", "VISE::_SET_INTERACTION_PROMPT_TEXT"),
                ("unknown-native-name", "VISE::_SET_PROMPT_TEXT"),
                ("vise-native-signature", "VISE::_SET_TEXT_LABEL"),
                ("vise-native-signature", "VISE::_CLEAR_TEXT_LABEL"),
                ("vise-native-signature", "VISE::_LOAD_OUTFIT_COLLECTION"),
                ("vise-native-signature", "VISE::_CREATE_VEHICLE"),
                ("vise-native-signature", "VISE::_SET_TIMECYCLE_VAR_OVERRIDE"),
            ],
        )
        self.assertTrue(all(d.severity == "error" for d in diags))
        self.assertIn("Did you mean VISE::_SHOW_HINT", diags[0].message)
        self.assertIn("`i32,buf->`", diags[1].message)
        self.assertIn("`u32,buf->b`", diags[3].message)

    def test_unknown_64bit_native_hash_is_error(self) -> None:
        src = """
        local BAD_NATIVE = "0xDEADBEEF12345678"
        vise.on_tick(function()
            pcall(vise.native.call, "0xCAFEBABE00112233", "->")
        end)
        """
        diags, hashes_checked, _ = self._validate(src)
        self.assertEqual(hashes_checked, 2)
        errors = [d for d in diags if d.severity == "error" and d.rule == "unknown-native-hash"]
        self.assertEqual(len(errors), 2)
        self.assertEqual({d.hash for d in errors}, {"0xDEADBEEF12345678", "0xCAFEBABE00112233"})

    def test_unknown_canonical_native_name_is_error_with_suggestion(self) -> None:
        src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PED::GET_VEHICLE_PED_IS_IN", "h,b->h", ped, false)
        end)
        """
        diags, _, names_checked = self._validate(src)
        self.assertEqual(names_checked, 1)
        self.assertEqual(len(diags), 1)
        self.assertEqual(diags[0].severity, "error")
        self.assertEqual(diags[0].rule, "unknown-native-name")
        self.assertIn("PED::GET_VEHICLE_PED_IS_USING", diags[0].message)

    def test_comments_do_not_trigger_false_positives(self) -> None:
        src = """
        -- Bogus hash in comment: 0xDEADBEEFDEADBEEF and PLAYER::SET_PLAYER_MODEL
        --[[
            Block comment with 0x1122334455667788 and 0x895CEAF912BFC7FF
        ]]
        local ok = true
        """
        diags, hashes_checked, names_checked = self._validate(src)
        self.assertEqual(diags, [])
        self.assertEqual(hashes_checked, 0)
        self.assertEqual(names_checked, 0)

    def test_set_player_model_dead_queue_warning_by_name_and_hash(self) -> None:
        src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PLAYER::SET_PLAYER_MODEL", "i32,u64,b->", 0, "0xC2EF4E3028B7EF11", false)
            pcall(vise.native.call, "0x895CEAF912BFC7FF", "i32,u64,b->", 0, "0xC2EF4E3028B7EF11", false)
        end)
        """
        diags, _, _ = self._validate(src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["dead-native-set-player-model", "dead-native-set-player-model"])
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("dead write-only queue", d.message)

    def test_noop_stub_warning_by_hash_and_name(self) -> None:
        src = """
        vise.on_tick(function()
            pcall(vise.native.call, "0xBEA94C66007C50AC", "h,b->", ped, true)
            pcall(vise.native.call, "ENTITY::SET_ENTITY_CAN_ONLY_BE_DAMAGED_BY_SCRIPT_PARTICIPANTS", "h,b->", ped, true)
        end)
        """
        diags, _, _ = self._validate(src)
        noop_diags = [d for d in diags if d.rule == "noop-stub"]
        self.assertEqual(len(noop_diags), 2)
        self.assertTrue(all(d.severity == "warning" for d in noop_diags))

    def test_crash_hazard_avx2_and_multi_cell_struct_warnings(self) -> None:
        src = """
        vise.on_tick(function()
            -- AVX2 48-byte struct param/return crash hazard
            pcall(vise.native.call, "0xB58652BD3DB0AEAE", "->")
            -- 24-byte multi-cell struct return crash hazard
            pcall(vise.native.call, "ITEMDATABASE::_GET_MODEL_PART_OFFSET", "u64,i32->u64", "0x0", 0)
        end)
        """
        diags, _, _ = self._validate(src)
        hazards = [d for d in diags if d.rule == "crash-hazard"]
        self.assertEqual(len(hazards), 2)
        self.assertTrue(all(d.severity == "warning" for d in hazards))
        self.assertIn("s48B,s48B->s48B", hazards[0].message)
        self.assertIn("struct(24B)", hazards[1].message)

    def test_u64_width_mismatch_flags_u32_but_allows_u64(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "STREAMING::REQUEST_MODEL", "u32->", 12345)
        end)
        """
        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "STREAMING::REQUEST_MODEL", "u64->", "0x4892BE1F9E76DE37")
        end)
        """
        bad_diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in bad_diags], ["u64-width-mismatch"])
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_radian_pitfall_on_cam_rot_and_heading(self) -> None:
        src = """
        local function bad_cam()
            local ok, rx, _ry, rz = pcall(vise.native.call, "CAMERA::GET_GAMEPLAY_CAM_ROT", "i32->v3", 2)
            local pitch = rx * math.pi / 180
            local yaw = math.rad(rz)
            return pitch, yaw
        end

        local function bad_heading(ped)
            local ok, hdg = pcall(vise.native.call, "ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
            local rad = hdg * (math.pi / 180.0)
            return rad
        end

        local function bad_clamp()
            local ok, rx, ry, rz = pcall(vise.native.call, "CAMERA::GET_GAMEPLAY_CAM_ROT", "i32->v3", 2)
            local pitch = clamp(rx, -89.0, 89.0)
            return pitch, ry, rz
        end
        """
        diags, _, _ = self._validate(src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules.count("radians-treated-as-degrees"), 3)
        self.assertEqual(rules.count("radians-clamped-as-degrees"), 1)

    def test_radian_correct_usage_has_no_warnings(self) -> None:
        src = """
        local function good_cam()
            local ok, rx, _ry, rz = pcall(vise.native.call, "CAMERA::GET_GAMEPLAY_CAM_ROT", "i32->v3", 2)
            local cos_p = math.cos(rx)
            local fx = -math.sin(rz) * cos_p
            local pitch_deg = clamp(math.deg(rx), -89.0, 89.0)
            return fx, pitch_deg
        end
        """
        diags, _, _ = self._validate(src)
        self.assertEqual(diags, [])

    def test_set_ped_armour_repurposed_timer_hazard_by_name_and_hash(self) -> None:
        src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PED::SET_PED_ARMOUR", "h,i32->", ped, 100)
            pcall(vise.native.call, "0x344739AAF8F29535", "h,i32->", ped, 100)
        end)
        """
        diags, _, _ = self._validate(src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["misnamed-native-set-ped-armour", "misnamed-native-set-ped-armour"])
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("CPedECS_C3E", d.message)
            self.assertIn("_FORCE_SET_PED_ARMOUR_ON_BODY_PART", d.message)

    def test_real_six_zone_armour_natives_pass_cleanly(self) -> None:
        src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART", "h,f32,i32,b->", ped, 100.0, 0, false)
            pcall(vise.native.call, "PED::_SET_PED_ARMOUR_ZONE_HEALTH", "h,f32,i32->", ped, 50.0, 1)
            local _ok, total = pcall(vise.native.call, "PED::_GET_PED_TOTAL_ARMOUR", "h->f32", ped)
        end)
        """
        diags, _, _ = self._validate(src)
        self.assertEqual(diags, [])

    def test_change_player_ped_event_only_hazard_by_name_and_hash(self) -> None:
        src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PLAYER::CHANGE_PLAYER_PED", "i32,h,b,b->", 0, ped, false, false)
            pcall(vise.native.call, "0xF4F8302A9720DDC6", "i32,h,b,b->", 0, ped, false, false)
        end)
        """
        diags, _, _ = self._validate(src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["dead-native-change-player-ped", "dead-native-change-player-ped"])
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("0x24A", d.message)
            self.assertIn("_CHANGE_PLAYER_TO_PED", d.message)

    def test_wanted_natives_with_i32_or_u32_instead_of_ped_handle_are_flagged(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PLAYER::SET_PLAYER_WANTED_LEVEL", "i32,i32->", 0, 5)
            pcall(vise.native.call, "PLAYER::GET_PLAYER_WANTED_LEVEL", "u32->i32", 0)
            pcall(vise.native.call, "PLAYER::CLEAR_PLAYER_WANTED_LEVEL", "i32->", 0)
            pcall(vise.native.call, "PLAYER::SET_POLICE_IGNORE_PLAYER", "i32,b->", 0, true)
            pcall(vise.native.call, "PLAYER::SET_EVERYONE_IGNORE_PLAYER", "u32,b->", 0, true)
            pcall(vise.native.call, "0x88C97E5E37D82C5F", "i32,i32->", 0, 3)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["wanted-ped-handle-abi"] * 6)
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("16-byte Ped handle", d.message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PLAYER::SET_PLAYER_WANTED_LEVEL", "h,i32->", ped, 5)
            pcall(vise.native.call, "PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", ped)
            pcall(vise.native.call, "PLAYER::CLEAR_PLAYER_WANTED_LEVEL", "h->", ped)
            pcall(vise.native.call, "PLAYER::SET_POLICE_IGNORE_PLAYER", "h,b->", ped, true)
            pcall(vise.native.call, "PLAYER::SET_EVERYONE_IGNORE_PLAYER", "h,b->", ped, true)
            pcall(vise.native.call, "0x88C97E5E37D82C5F", "handle,i32->", ped, 3)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_exact_abi_cell_count_checks_catch_gtav_signatures(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "TASK::CLEAR_PED_TASKS_IMMEDIATELY", "h->", ped)
            pcall(vise.native.call, "ENTITY::GET_ENTITY_VELOCITY", "h->v3", ped)
            pcall(vise.native.call, "ENTITY::SET_ENTITY_HEALTH", "h,i32->", ped, 200)
            pcall(vise.native.call, "ENTITY::GET_ENTITY_MAX_HEALTH", "h,b->i32", ped, false)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["abi-cell-count-mismatch"] * 4)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "TASK::CLEAR_PED_TASKS_IMMEDIATELY", "h,b,b->", ped, false, false)
            pcall(vise.native.call, "ENTITY::GET_ENTITY_VELOCITY", "h,i32->v3", ped, -1)
            pcall(vise.native.call, "ENTITY::SET_ENTITY_HEALTH", "h,i32,u64,u64,b,b->", ped, 200, "0x0", "0x0", false, false)
            pcall(vise.native.call, "ENTITY::GET_ENTITY_MAX_HEALTH", "h->i32", ped)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_new_load_scene_stop_misnamed_hazard_by_name_and_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "STREAMING::NEW_LOAD_SCENE_STOP", "->")
            pcall(vise.native.call, "0x0027EED4D15D9B32", "->")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(
            rules,
            ["misnamed-native-new-load-scene-stop", "misnamed-native-new-load-scene-stop"],
        )
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("STREAMING::LOAD_SCENE_STOP", d.message)
            self.assertIn("0x63C1863CA574FEE6", d.message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "STREAMING::LOAD_SCENE_STOP", "->")
            pcall(vise.native.call, "0x63C1863CA574FEE6", "->")
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_set_new_waypoint_at_coord_flags_packed_v3_and_allows_unpacked_f32(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "HUD::_SET_NEW_WAYPOINT_AT_COORD", "v3,i32->", 1.0, 2.0, 3.0, 0)
            pcall(vise.native.call, "HUD::_SET_NEW_WAYPOINT_AT_COORD", "vec3->", 1.0, 2.0, 3.0)
            pcall(vise.native.call, "0x43D5F41AED047FF0", "v3,i32->", 1.0, 2.0, 3.0, 0)
            pcall(vise.native.call, "HUD::_SET_NEW_WAYPOINT_AT_COORD", "f32,f32,f32->", 1.0, 2.0, 3.0)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["unpacked-waypoint-coord-abi"] * 4)
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("f32,f32,f32,i32->", d.message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "HUD::_SET_NEW_WAYPOINT_AT_COORD", "f32,f32,f32,i32->", 1.0, 2.0, 3.0, 0)
            pcall(vise.native.call, "0x43D5F41AED047FF0", "f32,f32,f32,u32->", 1.0, 2.0, 3.0, 0)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_set_cam_coord_and_set_cam_rot_require_trailing_bool_cell(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "CAMERA::SET_CAM_COORD", "i32,v3->", cam, 1.0, 2.0, 3.0)
            pcall(vise.native.call, "0x611B6219061182BE", "i32,v3,f32->", cam, 1.0, 2.0, 3.0, 0.0)
            pcall(vise.native.call, "CAMERA::SET_CAM_ROT", "i32,v3,i32->", cam, 0.1, 0.2, 0.3, 2)
            pcall(vise.native.call, "0xF52878E69C20597E", "i32,v3,i32,i32->", cam, 0.1, 0.2, 0.3, 2, 0)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["abi-cell-count-mismatch"] * 4)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "CAMERA::SET_CAM_COORD", "i32,v3,b->", cam, 1.0, 2.0, 3.0, true)
            pcall(vise.native.call, "CAMERA::SET_CAM_ROT", "i32,v3,i32,b->", cam, 0.1, 0.2, 0.3, 2, false)
            pcall(vise.native.call, "0x611B6219061182BE", "i32,v3,bool->", cam, 1.0, 2.0, 3.0, false)
            pcall(vise.native.call, "0xF52878E69C20597E", "i32,v3,i32,bool->", cam, 0.1, 0.2, 0.3, 2, true)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_is_vehicle_extra_turned_on_misnamed_door_hazard_by_name_and_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::IS_VEHICLE_EXTRA_TURNED_ON", "h,i32->b", veh, 1)
            pcall(vise.native.call, "0xDAE82BAE3137EEBD", "h,i32->b", veh, 1)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(
            rules,
            [
                "misnamed-native-is-vehicle-extra-turned-on",
                "misnamed-native-is-vehicle-extra-turned-on",
            ],
        )
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("CVehicleDoor", d.message)

    def test_stubbed_noop_vehicle_natives_flagged_by_name_and_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_DOORS_LOCKED_FOR_PLAYER", "h,i32,b->", veh, 0, true)
            pcall(vise.native.call, "0x047290F0CA65715E", "h,i32,b->", veh, 0, true)
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS", "h,b->", veh, true)
            pcall(vise.native.call, "VEHICLE::DETACH_VEHICLE_FROM_ANY_TOW_TRUCK", "h->b", veh)
            pcall(vise.native.call, "VEHICLE::SET_DISABLE_RANDOM_TRAINS_THIS_FRAME", "b->", true)
            pcall(vise.native.call, "VEHICLE::_GET_IS_VEHICLE_STUCK", "h->b", veh)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["noop-stub"] * 6)
        self.assertIn("_SET_VEHICLE_DOORS_LOCKED_FOR_PED", diags[0].message)
        self.assertIn("_SET_VEHICLE_DOORS_LOCKED_FOR_PED", diags[1].message)
        self.assertIn("SET_VEHICLE_DOORS_LOCKED", diags[2].message)
        self.assertIn("DETACH_VEHICLE_FROM_TOW_TRUCK", diags[3].message)
        self.assertIn("SET_RANDOM_TRAINS", diags[4].message)
        self.assertIn("IS_VEHICLE_STUCK_TIMER_UP", diags[5].message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::_SET_VEHICLE_DOORS_LOCKED_FOR_PED", "h,h,b->", veh, ped, true)
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_DOORS_LOCKED", "h,i32->", veh, 2)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_set_vehicle_forward_speed_requires_third_bool_cell(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_FORWARD_SPEED", "h,f32->", veh, 30.0)
            pcall(vise.native.call, "0x60ED09180606D50B", "h,f32->", veh, 30.0)
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_FORWARD_SPEED", "h,f32,i32->", veh, 30.0, 0)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["abi-cell-count-mismatch"] * 3)
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("h,f32,b->", d.message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_FORWARD_SPEED", "h,f32,b->", veh, 30.0, false)
            pcall(vise.native.call, "0x60ED09180606D50B", "handle,f32,bool->", veh, 45.0, true)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_set_vehicle_on_ground_properly_requires_five_cells_and_bool_p1(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY", "h->b", veh)
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY", "h,f32->b", veh, 5.0)
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY", "h,b,i32->b", veh, true, 0)
            pcall(vise.native.call, "0xFE1F80AD8D9CCCDA", "h,f32,i32,b->b", veh, 5.0, 0, false)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["abi-cell-count-mismatch"] * 4)
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("h,b,i32,b->b", d.message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY", "h,b,i32,b->b", veh, true, 0, false)
            pcall(vise.native.call, "0xFE1F80AD8D9CCCDA", "handle,bool,i32,bool->b", veh, false, 0, false)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_apply_inventory_updates_stubbed_noop_flagged_by_name_and_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "INVENTORY::_APPLY_INVENTORY_UPDATES", "->")
            pcall(vise.native.call, "0x1CBAF3CD83359F0E", "->")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["noop-stub", "noop-stub"])
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("0x03E82AB0", d.message)
            self.assertIn("INVENTORY::_APPLY_INVENTORY_UPDATES", d.message)

    def test_set_ammo_in_clip_flags_u32_i32_and_allows_guid_ptr(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "WEAPON::SET_AMMO_IN_CLIP", "h,u32,i32->b", ped, 0x63701876, 30)
            pcall(vise.native.call, "WEAPON::SET_AMMO_IN_CLIP", "h,i32,i32->b", ped, 12345, 30)
            pcall(vise.native.call, "0x29A34B68232D56CB", "handle,u32,i32->", ped, 0x63701876, 30)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["set-ammo-in-clip-guid-ptr-abi"] * 3)
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("Guid*", d.message)
            self.assertIn("_REFILL_AMMO_IN_CURRENT_PED_WEAPON", d.message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "WEAPON::SET_AMMO_IN_CLIP", "h,u64,i32->b", ped, guid_ptr, 30)
            pcall(vise.native.call, "0x29A34B68232D56CB", "h,u64,i32->b", ped, guid_ptr, 30)
            pcall(vise.native.call, "WEAPON::SET_AMMO_IN_CLIP", "h,buf,i32->b", ped, guid_buf, 30)
            pcall(vise.native.call, "WEAPON::SET_AMMO_IN_CLIP", "h,buffer,i32->b", ped, guid_buf, 30)
            pcall(vise.native.call, "WEAPON::_REFILL_AMMO_IN_CURRENT_PED_WEAPON", "h->b", ped)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_set_total_ped_damage_modifier_direction_trap_when_gt_one(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PED::_SET_TOTAL_PED_DAMAGE_MODIFIER", "h,f32->", ped, 100.0)
            pcall(vise.native.call, "0xF14EF1058EFF53D6", "h,f32->", ped, 2.5)
            pcall(vise.native.call, "PED::_SET_TOTAL_PED_DAMAGE_MODIFIER", "h,f32->", ped, if ohk then 50.0 else 1.0)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["damage-modifier-direction-trap"] * 3)
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("INCOMING", d.message)
            self.assertIn("PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE", d.message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PED::_SET_TOTAL_PED_DAMAGE_MODIFIER", "h,f32->", ped, 0.0)
            pcall(vise.native.call, "PED::_SET_TOTAL_PED_DAMAGE_MODIFIER", "h,f32->", ped, 0.5)
            pcall(vise.native.call, "PED::_SET_TOTAL_PED_DAMAGE_MODIFIER", "h,f32->", ped, 1.0)
            pcall(vise.native.call, "PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE", "h,i32,f32->", ped, 0, 100.0)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_set_rain_orphaned_write_only_flagged_by_name_and_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "MISC::SET_RAIN", "f32->", 0.75)
            pcall(vise.native.call, "0xD97CF029E6C203FA", "f32->", -1.0)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["dead-native-set-rain", "dead-native-set-rain"])
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("0x14AB46404", d.message)

    def test_set_wind_direction_misnamed_wetness_flagged_by_name_and_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "MISC::SET_WIND_DIRECTION", "f32->", 1.5)
            pcall(vise.native.call, "0xA0A82DD5D52BBF6E", "f32->", 0.5)
            pcall(vise.native.call, "MISC::_CLEAR_WIND_DIRECTION", "->")
            pcall(vise.native.call, "0xA117AF47CF2C2E11", "->")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["misnamed-native-set-wind-direction"] * 4)
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("surface wetness", d.message)
            self.assertIn("0x14AB46410", d.message)

    def test_stubbed_noop_weather_natives_flagged_by_name_and_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "MISC::_EXCLUDE_WEATHER_TYPE", "u32->", 0x54A69840)
            pcall(vise.native.call, "0x393BEE86D6E94CF2", "->")
            pcall(vise.native.call, "MISC::_RESET_WEATHER_OVERRIDES", "->")
            pcall(vise.native.call, "0x06E9466BDBC31217", "->")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["noop-stub"] * 4)
        self.assertIn("MISC::_EXCLUDE_WEATHER_TYPE", diags[0].message)
        self.assertIn("MISC::_EXCLUDE_WEATHER_TYPE", diags[1].message)
        self.assertIn("MISC::_RESET_WEATHER_OVERRIDES", diags[2].message)
        self.assertIn("MISC::_RESET_WEATHER_OVERRIDES", diags[3].message)

    def test_clock_and_weather_state_require_fourth_bool_cell(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "CLOCK::SET_CLOCK_TIME", "i32,i32,i32->", 12, 0, 0)
            pcall(vise.native.call, "0x04D21127C5AD3A60", "i32,i32,i32,i32->", 12, 0, 0, 0)
            pcall(vise.native.call, "MISC::SET_CURR_WEATHER_STATE", "u32,u32,f32->", 0x54A69840, 0xB677829F, 0.5)
            pcall(vise.native.call, "0x5E2192A205C1C357", "u32,u32,f32,i32->", 0x54A69840, 0xB677829F, 0.5, 1)
            pcall(vise.native.call, "WATER::GET_WATER_HEIGHT", "f32,f32,f32,u64->b", 1.0, 2.0, 3.0, out_ptr)
            pcall(vise.native.call, "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE", "i32->", 8)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules, ["abi-cell-count-mismatch"] * 6)
        self.assertIn("i32,i32,i32,b->", diags[0].message)
        self.assertIn("i32,i32,i32,b->", diags[1].message)
        self.assertIn("u32,u32,f32,b->", diags[2].message)
        self.assertIn("u32,u32,f32,b->", diags[3].message)
        self.assertIn("v3,u64->b", diags[4].message)
        self.assertIn("i32,b->", diags[5].message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", 12, 0, 0, false)
            pcall(vise.native.call, "0x04D21127C5AD3A60", "i32,i32,i32,bool->", 18, 30, 0, true)
            pcall(vise.native.call, "MISC::SET_CURR_WEATHER_STATE", "u32,u32,f32,b->", 0x54A69840, 0xB677829F, 0.5, true)
            pcall(vise.native.call, "0x5E2192A205C1C357", "u32,u32,f32,bool->", 0x54A69840, 0xB677829F, 0.5, false)
            pcall(vise.native.call, "WATER::GET_WATER_HEIGHT", "v3,u64->b", 1.0, 2.0, 3.0, out_ptr)
            pcall(vise.native.call, "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE", "i32,b->", 8, true)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_removed_ped_and_anim_natives_flagged_with_exact_replacements(self) -> None:
        bad_src = """
        local LEGACY_RESET = "0xC1E8A365BF3B29F2"
        local LEGACY_NAME = "TASK::TASK_PLAY_ANIM_ADVANCED"
        vise.on_tick(function()
            pcall(vise.native.call, "PED::SET_PED_RESET_FLAG", "h,i32,b->", ped, 1, true)
            pcall(vise.native.call, "PED::GET_PED_RESET_FLAG", "h,i32->b", ped, 1)
            pcall(vise.native.call, "0xAF9E59B1B1FBF2A0", "h,i32->b", ped, 1)
            pcall(vise.native.call, "PED::SET_PED_SUFFERS_CRITICAL_HITS", "h,b->", ped, false)
            pcall(vise.native.call, "0xEBD76F2359F190AC", "h,b->", ped, false)
            pcall(vise.native.call, "PED::SET_PED_TO_RAGDOLL", "h,i32,i32,i32,b,b,b->", ped, 1000, 1000, 0, false, false, false)
            pcall(vise.native.call, "0xAE99FB955581844A", "h->", ped)
            pcall(vise.native.call, "TASK::TASK_PLAY_ANIM", "h,s,s,f32->", ped, "dict", "clip", 8.0)
            pcall(vise.native.call, "0xEA47FE3719165B94", "h,u32,u32->", ped, 1, 2)
            pcall(vise.native.call, "TASK::TASK_PLAY_ANIM_ADVANCED", "h,u32,u32->", ped, 1, 2)
            pcall(vise.native.call, "0x83CDB10EA29B370B", "h,u32,u32->", ped, 1, 2)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        removed_diags = [d for d in diags if d.rule == "removed-legacy-native"]
        self.assertEqual(len(removed_diags), 13)
        self.assertTrue(all(d.severity == "error" for d in removed_diags))
        self.assertEqual(
            len([d for d in diags if d.rule == "unsupported-signature-token"]), 2
        )

        by_native: dict[str, list[str]] = {}
        for d in removed_diags:
            assert d.native is not None
            by_native.setdefault(d.native, []).append(d.message)

        self.assertTrue(all("PED::SET_PED_CONFIG_FLAG" in m for m in by_native["PED::SET_PED_RESET_FLAG"]))
        self.assertTrue(all("PED::GET_PED_CONFIG_FLAG" in m for m in by_native["PED::GET_PED_RESET_FLAG"]))
        self.assertTrue(all("209" in m and "PCF_NoCriticalHits" in m for m in by_native["PED::SET_PED_SUFFERS_CRITICAL_HITS"]))
        self.assertTrue(all("PED::_REQUEST_RAGDOLL_FOR_PED" in m for m in by_native["PED::SET_PED_TO_RAGDOLL"]))
        self.assertTrue(all("TASK::PLAY_ENTITY_SCRIPTED_ANIM" in m for m in by_native["TASK::TASK_PLAY_ANIM"]))
        self.assertTrue(all("TASK::PLAY_ENTITY_SCRIPTED_ANIM" in m for m in by_native["TASK::TASK_PLAY_ANIM_ADVANCED"]))

    def test_anim_dict_and_stop_anim_task_reject_string_and_allow_u32_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "STREAMING::REQUEST_ANIM_DICT", "s->", "amb@world")
            pcall(vise.native.call, "0xCDE06B4B579D5D52", "str->", "amb@world")
            pcall(vise.native.call, "STREAMING::HAS_ANIM_DICT_LOADED", "s->b", "amb@world")
            pcall(vise.native.call, "0xFF64BF35D8009017", "string->b", "amb@world")
            pcall(vise.native.call, "TASK::STOP_ANIM_TASK", "h,s,s,f32->", ped, "dict", "clip", -4.0)
            pcall(vise.native.call, "0x2BF15FF56800C95E", "h,u32,str,f32->", ped, 0x1234, "clip", -4.0)
            pcall(vise.native.call, "STREAMING::REQUEST_CLIP_SET", "s->", "move_m@drunk")
            pcall(vise.native.call, "ENTITY::IS_ENTITY_PLAYING_ANIM", "h,s,s,i32->b", ped, "dict", "clip", 3)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        anim_diags = [d for d in diags if d.rule == "anim-hash-string-abi"]
        self.assertEqual(len(anim_diags), 8)
        # `s` is not a token at all; `str` / `string` are, which leaves the warning above as
        # the only thing standing between a string and these hash arguments.
        self.assertEqual(
            len([d for d in diags if d.rule == "unsupported-signature-token"]), 7
        )
        for d in anim_diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("JOAAT32", d.message)

        good_src = """
        vise.on_tick(function()
            local dict_hash = vise.joaat("amb@world")
            local clip_hash = vise.joaat("idle_a")
            pcall(vise.native.call, "STREAMING::REQUEST_ANIM_DICT", "u32->", dict_hash)
            pcall(vise.native.call, "STREAMING::HAS_ANIM_DICT_LOADED", "u32->b", dict_hash)
            pcall(vise.native.call, "TASK::STOP_ANIM_TASK", "h,u32,u32,f32->", ped, dict_hash, clip_hash, -4.0)
            pcall(vise.native.call, "STREAMING::REQUEST_CLIP_SET", "u32->", vise.joaat("move_m@drunk"))
            pcall(vise.native.call, "ENTITY::IS_ENTITY_PLAYING_ANIM", "h,u32,u32,i32->b", ped, dict_hash, clip_hash, 3)
            pcall(vise.native.call, "PED::SET_PED_CONFIG_FLAG", "h,i32,b->", ped, 540, true)
            pcall(vise.native.call, "PED::GET_PED_CONFIG_FLAG", "h,i32->b", ped, 540)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_get_ped_config_flag_catches_removed_third_gtav_arg(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PED::GET_PED_CONFIG_FLAG", "h,i32,b->b", ped, 540, true)
            pcall(vise.native.call, "0x376D4AEC811ACEE7", "h,i32,b->b", ped, 6, false)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["abi-cell-count-mismatch"] * 2)
        for d in diags:
            self.assertIn("h,i32->b", d.message)

    def test_removed_ped_spawning_and_group_natives_flagged_with_replacements(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PED::CREATE_PED", "i32,u64,v3,f32,b,b->h", 4, "0x0", 0, 0, 0, 0.0, false, false)
            pcall(vise.native.call, "0xD49F9B0955C367DE", "i32,u64->", 4, "0x0")
            pcall(vise.native.call, "PED::CREATE_RANDOM_PED", "v3->h", 0, 0, 0)
            pcall(vise.native.call, "0xB4AC7D0CF06BFE8F", "v3->h", 0, 0, 0)
            pcall(vise.native.call, "PED::CLONE_PED", "h,f32,b,b->h", ped, 0.0, false, false)
            pcall(vise.native.call, "0xEF29A16337FACADB", "h->", ped)
            pcall(vise.native.call, "PED::GET_PED_TYPE", "h->i32", ped)
            pcall(vise.native.call, "0xFF059E1E4C01E63C", "h->i32", ped)
            pcall(vise.native.call, "PED::SET_PED_NEVER_LEAVES_GROUP", "h,b->", ped, true)
            pcall(vise.native.call, "0x3DBFC55D5C9BB447", "h,b->", ped, true)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual(len(diags), 10)
        self.assertEqual([d.rule for d in diags], ["removed-legacy-native"] * 10)
        self.assertTrue(all(d.severity == "error" for d in diags))

        by_native: dict[str, list[str]] = {}
        for d in diags:
            assert d.native is not None
            by_native.setdefault(d.native, []).append(d.message)

        self.assertTrue(all("_CREATE_PED_OUTFIT" in m for m in by_native["PED::CREATE_PED"]))
        self.assertTrue(all("_CREATE_PED_POPULATION_SET" in m for m in by_native["PED::CREATE_RANDOM_PED"]))
        self.assertTrue(all("_CLONE_PED_ASYNC" in m for m in by_native["PED::CLONE_PED"]))
        self.assertTrue(all("STREAMING::IS_MODEL_A_PED" in m for m in by_native["PED::GET_PED_TYPE"]))
        self.assertTrue(all("222" in m and "PCF_NeverLeavesGroup" in m for m in by_native["PED::SET_PED_NEVER_LEAVES_GROUP"]))

    def test_get_player_group_trap_flagged_and_ped_group_index_allowed(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PLAYER::GET_PLAYER_GROUP", "i32->i32", 0)
            pcall(vise.native.call, "0xCF9B81F4F8A39054", "i32->i32", 0)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["trap-native-get-player-group"] * 2)
        for d in diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("PED::GET_PED_GROUP_INDEX", d.message)

        good_src = """
        vise.on_tick(function()
            local _ok, grp = pcall(vise.native.call, "PED::GET_PED_GROUP_INDEX", "h->h", ped)
            pcall(vise.native.call, "PED::SET_PED_AS_GROUP_LEADER", "h,h,b->", ped, grp, true)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_add_relationship_group_rejects_string_and_allows_u32_hash(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "PED::ADD_RELATIONSHIP_GROUP", "s,ptr->b", "BODYGUARDS", out_ptr)
            pcall(vise.native.call, "0xD6A6DBC9C781CF9A", "str,ptr->b", "BODYGUARDS", out_ptr)
            pcall(vise.native.call, "PED::ADD_RELATIONSHIP_GROUP", "string,u64->b", "BODYGUARDS", "0x0")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rel_diags = [d for d in diags if d.rule == "rel-group-hash-string-abi"]
        self.assertEqual(len(rel_diags), 3)
        # `s` and `ptr` (twice) are not tokens; `str` and `string` are.
        self.assertEqual(
            len([d for d in diags if d.rule == "unsupported-signature-token"]), 3
        )
        for d in rel_diags:
            self.assertEqual(d.severity, "warning")
            self.assertIn("JOAAT32", d.message)
            self.assertIn("u32,u64->b", d.message)

        good_src = """
        vise.on_tick(function()
            local h = vise.joaat("BODYGUARDS")
            pcall(vise.native.call, "PED::ADD_RELATIONSHIP_GROUP", "u32,u64->b", h, "0x0")
            pcall(vise.native.call, "0xD6A6DBC9C781CF9A", "u32,u64->b", h, "0x0")
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_set_ambient_vehicle_range_multiplier_misnamed_cap_and_clear_area_abi(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::SET_AMBIENT_VEHICLE_RANGE_MULTIPLIER_THIS_FRAME", "f32->", 3.0)
            pcall(vise.native.call, "0xFA3FF61B2CBDA50C", "f32->", 3.0)
            pcall(vise.native.call, "MISC::CLEAR_AREA", "v3,f32,b,b,b,b->", 0, 0, 0, 100.0, true, false, false, false)
            pcall(vise.native.call, "PED::SET_PED_AS_GROUP_LEADER", "h,h->", ped, grp)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual(
            [d.rule for d in diags],
            [
                "misnamed-native-set-ambient-vehicle-range",
                "misnamed-native-set-ambient-vehicle-range",
                "abi-cell-count-mismatch",
                "abi-cell-count-mismatch",
            ],
        )
        self.assertIn("_SET_VEHICLE_DENSITY_MULTIPLIER_CAP", diags[0].message)
        self.assertIn("0x0A4A7D1C", diags[1].message)
        self.assertIn("v3,f32,u64->", diags[2].message)
        self.assertIn("h,h,b->", diags[3].message)

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP", "f32->", 3.0)
            pcall(vise.native.call, "MISC::CLEAR_AREA", "v3,f32,u64->", 0.0, 0.0, 0.0, 100.0, "0x0000000000000000")
            pcall(vise.native.call, "PED::SET_PED_AS_GROUP_LEADER", "h,h,b->", ped, grp, true)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_cli_json_strict_and_check_flags(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            warn_file = tmp_path / "warn_mod.luau"
            warn_file.write_text(
                'vise.on_tick(function() pcall(vise.native.call, "0x895CEAF912BFC7FF", "i32,u64,b->", 0, "0x0", false) end)\n',
                encoding="utf-8",
            )
            err_file = tmp_path / "err_mod.luau"
            err_file.write_text(
                'vise.on_tick(function() pcall(vise.native.call, "0x0123456789ABCDEF", "->") end)\n',
                encoding="utf-8",
            )
            ok_file = tmp_path / "ok_mod.luau"
            ok_file.write_text(
                'vise.on_tick(function() pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32") end)\n',
                encoding="utf-8",
            )

            # Warnings alone pass without --strict, fail with --strict.
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc_non_strict = validator.main([str(warn_file), "--json"])
            self.assertEqual(rc_non_strict, 0)
            parsed = json.loads(buf.getvalue())
            self.assertTrue(parsed["passed"])
            self.assertEqual(parsed["summary"]["warnings"], 1)
            self.assertEqual(parsed["summary"]["errors"], 0)

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc_strict = validator.main([str(warn_file), "--strict", "--json"])
            self.assertEqual(rc_strict, 1)
            parsed_strict = json.loads(buf.getvalue())
            self.assertFalse(parsed_strict["passed"])

            # Errors fail even without --strict.
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc_err = validator.main([str(err_file), "--check"])
            self.assertEqual(rc_err, 1)
            self.assertIn("unknown-native-hash", buf.getvalue())

            # Clean file passes with --strict --check.
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc_ok = validator.main([str(ok_file), "--strict", "--check"])
            self.assertEqual(rc_ok, 0)
            self.assertIn("OK:", buf.getvalue())

            # Missing path returns exit code 2.
            err_buf = io.StringIO()
            with redirect_stderr(err_buf):
                rc_missing = validator.main([str(tmp_path / "does_not_exist.luau")])
            self.assertEqual(rc_missing, 2)

    def test_runtime_signature_tokens_and_malformed_signatures(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "ptr->i32", p)
            pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "s,cstr,text->f64", a, b, c)
            pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "i32")
            pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "i32,,u32->", 1, 2)
            vise.native.interface_call(0x100, 2, "h,ptr->i32", ent, p)
            pcall(vise.native.interface_call, 0x100, 3, "h,i32", ent, 1)
            pcall(vise.native.interface_call, 0x100, 4, "i32->buf", 1)
            pcall(vise.native.interface_call, 0x100, 5, "buf->buffer", b)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        rules = [d.rule for d in diags]
        self.assertEqual(rules.count("unsupported-signature-token"), 8)
        self.assertEqual(rules.count("malformed-native-signature"), 3)
        self.assertTrue(all(d.severity == "error" for d in diags))
        self.assertEqual(
            sum("only allowed as a native argument" in d.message for d in diags), 2
        )

        good_src = """
        vise.on_tick(function()
            local ok, v = pcall(
                vise.native.interface_call,
                0x100,
                1,
                "i32,u32,b,bool,f32,i64,u64,h,handle,v3,vec3->v3",
                1, 2, true, false, 1.5, 10, "0x0", h1, h2, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0
            )
            local name = buffer.create(16)
            local out = buffer.create(64)
            pcall(vise.native.interface_call, 0x100, 6, "buf,buffer,i32->i32", name, out, 8)
            pcall(vise.native.interface_call, 0x100, 7, "str,string,i32->str", "one", "two", 8)
            pcall(vise.native.interface_call, 0x100, 8, "->string")
            return ok, v
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_native_and_interface_call_arity_and_vararg_skip(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped)
            pcall(vise.native.call, "ENTITY::SET_ENTITY_COORDS", "h,v3->", ped, 1.0, 2.0)
            vise.native.interface_call(0x200, 4, "h,vec3->v3", ent, 1.0, 2.0, 3.0, 4.0)
            pcall(vise.native.interface_call, 0x200, 5, "->i32", 99)
            pcall(vise.native.interface_call, 0x200, 6, "str,i32->str", "one")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["native-call-arity-mismatch"] * 5)
        self.assertTrue(all(d.severity == "error" for d in diags))
        self.assertIn("consumes 3 Lua args", diags[1].message)
        self.assertIn("consumes 3 Lua args", diags[2].message)

        good_src = """
        local function fwd(target, ...)
            return pcall(vise.native.call, target, "h,v3->v3", ...)
        end
        local function fwd_iface(...)
            return vise.native.interface_call(0x200, 4, "h,vec3->v3", ped, ...)
        end
        vise.on_tick(function()
            pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
            vise.native.interface_call(0x200, 4, "h,vec3->v3", ent, 1.0, 2.0, 3.0)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_native_in_ui_callback_flags_menu_and_hud(self) -> None:
        bad_src = """
        local function draw_hud()
            pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32")
        end
        vise.ui.on_hud(draw_hud)
        vise.ui.on_menu(function()
            if vise.ui.button("Click") then
                vise.native.call("CLOCK::GET_CLOCK_HOURS", "->i32")
                pcall(vise.native.interface_call, 0x10, 1, "->")
            end
        end)
        vise.ui.on_hud(function()
            pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["native-in-ui-callback"] * 4)
        self.assertTrue(all(d.severity == "error" for d in diags))

        good_src = """
        local pending = false
        vise.ui.on_menu(function()
            vise.ui.text("Do not call vise.native.call here")
            if vise.ui.button("Run") then
                pending = true
            end
        end)
        vise.on_tick(function()
            if pending then
                pending = false
                pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32")
                pcall(vise.native.interface_call, 0x10, 1, "->")
            end
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_removed_global_print_flagged_without_false_positives(self) -> None:
        bad_src = """
        vise.on_tick(function()
            print("hello")
            print (1, 2, 3)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["removed-global-print", "removed-global-print"])
        self.assertTrue(all(d.severity == "error" for d in diags))

        good_src = """
        local function sprint(x) return x end
        local obj = {}
        function obj:print(msg) return msg end
        -- print("in comment")
        vise.on_tick(function()
            vise.log("avoid print(x) in scripts")
            obj.print("member")
            obj:print("method")
            sprint("ok")
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_input_key_validation_matches_input_keys_cpp(self) -> None:
        bad_src = """
        vise.on_tick(function()
            if vise.input.is_down("SPACE_BAR") then end
            if vise.input.just_pressed("F25") then end
            if vise.input.is_down("F0") then end
            if pcall(vise.input.just_pressed, "NOT_A_KEY") then end
            if vise.input.is_down("") then end
            if vise.input.is_down("!") then end
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["invalid-input-key"] * 6)
        self.assertTrue(all(d.severity == "error" for d in diags))
        self.assertIn("SPACEBAR", diags[0].message)

        good_src = """
        local dynamic_key = "F6"
        vise.on_tick(function()
            if vise.input.is_down("a") then end
            if vise.input.is_down("9") then end
            if vise.input.is_down("/") then end
            if vise.input.is_down("\\") then end
            if vise.input.just_pressed("F1") then end
            if vise.input.just_pressed("f24") then end
            if vise.input.just_pressed("NUMPAD0") then end
            if vise.input.is_down("APOSTROPHE") then end
            if vise.input.just_pressed(dynamic_key) then end
            if vise.input.is_down(0x20) then end
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_source_over_watcher_limit_enforces_262144_bytes(self) -> None:
        exact_src = "-- " + ("a" * (262144 - 3))
        self.assertEqual(len(exact_src.encode("utf-8")), 262144)
        exact_diags, _, _ = self._validate(exact_src)
        self.assertEqual(exact_diags, [])

        over_src = "-- " + ("a" * (262145 - 3))
        self.assertEqual(len(over_src.encode("utf-8")), 262145)
        over_diags, _, _ = self._validate(over_src)
        self.assertEqual([d.rule for d in over_diags], ["source-over-watcher-limit"])
        self.assertEqual(over_diags[0].severity, "error")
        self.assertIn("262145", over_diags[0].message)

    def test_source_limit_follows_max_source_bytes(self) -> None:
        # A vise.ini may raise max_source_bytes; the validator checks against the same number.
        src = "-- " + ("a" * (300 * 1024 - 3))
        default_diags, _, _ = validator.validate_source(src, "test.luau", self.catalog)
        self.assertEqual([d.rule for d in default_diags], ["source-over-watcher-limit"])
        raised_diags, _, _ = validator.validate_source(
            src, "test.luau", self.catalog, max_source_bytes=524288
        )
        self.assertEqual(raised_diags, [])

    def test_cli_max_source_bytes_option(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            script = pathlib.Path(tmp) / "big.luau"
            script.write_bytes(b"-- " + b"a" * (300 * 1024 - 3))

            def run(*extra: str) -> tuple[int, dict]:
                buf = io.StringIO()
                with redirect_stdout(buf):
                    rc = validator.main([str(script), "--strict", "--json", *extra])
                return rc, json.loads(buf.getvalue())

            rc, payload = run()
            self.assertEqual(rc, 1)
            self.assertIn("262144-byte", json.dumps(payload))

            rc, payload = run("--max-source-bytes", "524288")
            self.assertEqual(rc, 0)

            # Out-of-range values are clamped the way the runtime clamps vise.ini.
            rc, payload = run("--max-source-bytes", "12")
            self.assertEqual(rc, 1)
            self.assertIn("4096-byte", json.dumps(payload))
            rc, payload = run("--max-source-bytes", "999999999")
            self.assertEqual(rc, 0)

    def test_repo_scripts_directory_passes_strict(self) -> None:
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = validator.main([str(REPO_ROOT / "scripts"), "--strict", "--json"])
        payload = json.loads(buf.getvalue())
        self.assertEqual(
            rc,
            0,
            msg=f"Repo scripts/ failed strict validation: {json.dumps(payload['diagnostics'], indent=2)}",
        )
        self.assertGreaterEqual(payload["summary"]["files_scanned"], 10)

    def test_require_valid_stdlib_modules_and_nested_module_pass_cleanly(self) -> None:
        src = """
        local Math = require("math_helpers")
        local MenuBridge = require("menu_bridge")
        local Vehicle = require("vehicle_helpers")
        local ok_pcall, Math2 = pcall(require, "math_helpers")
        local Math3 = require "math_helpers"
        -- require("../ignored_in_comment")
        local s = 'require("C:\\\\ignored_in_string")'
        local obj = {}
        function obj.require(x) return x end
        obj.require("../not_global")
        obj:require("../not_global_method")
        local function my_require(x) return x end
        my_require("../helper")
        """
        diags, _, _ = validator.validate_source(
            src,
            "scripts/examples/test_valid_require.luau",
            self.catalog,
            source_path=REPO_ROOT / "scripts" / "examples" / "test_valid_require.luau",
        )
        self.assertEqual(diags, [])

        # Nested module inside a temporary scripts/lib/sub/mod.luau tree resolves cleanly.
        with tempfile.TemporaryDirectory() as tmp:
            scripts_dir = pathlib.Path(tmp) / "scripts"
            (scripts_dir / "lib" / "sub").mkdir(parents=True)
            (scripts_dir / "lib" / "sub" / "mod.luau").write_text("return {}\n", encoding="utf-8")
            caller = scripts_dir / "my_mod.luau"
            caller.write_text('local M = require("sub/mod")\nreturn M\n', encoding="utf-8")
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = validator.main([str(caller), "--strict", "--json"])
            payload = json.loads(buf.getvalue())
            self.assertEqual(rc, 0, msg=json.dumps(payload["diagnostics"], indent=2))
            self.assertEqual(payload["diagnostics"], [])

    def test_require_rejects_traversal_backslashes_drive_letters_and_invalid_names(self) -> None:
        bad_src = """
        local a = require("../secret")
        local b = require("foo/../bar")
        local c = require("C:\\\\foo")
        local d = require("sub\\\\mod")
        local e = require("/math_helpers")
        local f = require("math_helpers/")
        local g = require(".hidden")
        local h = require("trailing.")
        local i = require("")
        local j = require()
        local k = require("CON")
        local l = require("a/b/c/d/e")
        local m = pcall(require, "../pcall_secret")
        local n = require "../shorthand_secret"
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["invalid-require-module"] * 14)
        self.assertTrue(all(d.severity == "error" for d in diags))
        self.assertIn("..", diags[0].message)
        self.assertIn("..", diags[1].message)
        self.assertIn("backslash", diags[2].message.lower())
        self.assertIn("backslash", diags[3].message.lower())
        self.assertIn("leading or trailing '/'", diags[4].message)
        self.assertIn("leading or trailing '/'", diags[5].message)
        self.assertIn("leading or trailing '.'", diags[6].message)
        self.assertIn("leading or trailing '.'", diags[7].message)
        self.assertIn("empty", diags[8].message.lower())
        self.assertIn("reserved", diags[10].message.lower())
        self.assertIn("depth", diags[11].message.lower())

    def test_require_non_literal_emits_warning(self) -> None:
        src = """
        local mod_name = "math_helpers"
        local a = require(mod_name)
        local b = require("math_" .. "helpers")
        local ok, c = pcall(require, mod_name)
        """
        diags, _, _ = self._validate(src)
        self.assertEqual([d.rule for d in diags], ["dynamic-require-module"] * 3)
        self.assertTrue(all(d.severity == "warning" for d in diags))

    def test_require_missing_module_checked_inside_scripts_tree(self) -> None:
        src = """
        local ok_mod = require("math_helpers")
        local missing = require("does_not_exist")
        local typo = require("math_helper")
        """
        diags, _, _ = validator.validate_source(
            src,
            "scripts/examples/test_missing_mod.luau",
            self.catalog,
            source_path=REPO_ROOT / "scripts" / "examples" / "test_missing_mod.luau",
        )
        self.assertEqual([d.rule for d in diags], ["missing-require-module", "missing-require-module"])
        self.assertTrue(all(d.severity == "error" for d in diags))
        self.assertIn("scripts/lib/does_not_exist.luau", diags[0].message)
        self.assertIn("math_helpers", diags[1].message)

        # Standalone file outside any scripts/ tree should not fail missing-module lookup.
        standalone_diags, _, _ = self._validate('local x = require("does_not_exist")\n')
        self.assertEqual(standalone_diags, [])

    def test_vise_menu_in_ui_render_and_ui_callbacks_flagged(self) -> None:
        bad_src = """
        local function render_overlay()
            vise.menu.sync("{}")
            local _cmd = vise.menu.poll_cmd()
        end
        vise.ui.on_render(render_overlay)

        vise.ui.on_render(function()
            vise.menu.sync("{}")
            pcall(vise.menu.poll_cmd)
        end)

        vise.ui.on_menu(function()
            vise.menu.sync("{}")
        end)

        vise.ui.on_hud(function()
            vise.menu.poll_cmd()
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["menu-in-ui-callback"] * 6)
        self.assertTrue(all(d.severity == "error" for d in diags))
        self.assertIn("vise.menu.sync", diags[0].message)
        self.assertIn("vise.ui.on_render", diags[0].message)
        self.assertIn("vise.menu.poll_cmd", diags[1].message)

        good_src = """
        vise.ui.on_render(function()
            vise.ui.text("Do not call vise.menu.sync or vise.menu.poll_cmd here")
        end)
        vise.on_tick(function()
            vise.menu.sync("{}")
            local _cmd = vise.menu.poll_cmd()
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])


    def test_vise_builtin_natives_by_64bit_hash_pass_and_flag_bad_signature(self) -> None:
        good_src = """
        local H_HINT = "0x56495345484E5431"
        local H_PROMPT = "0x5649534549505431"
        local H_SET_LBL = "0x5649534554584C31"
        local H_CLR_LBL = "0x5649534554584C30"
        vise.on_tick(function()
            pcall(vise.native.call, "0x56495345484E5431", "buf,buf,f32,u32,u32,u32,u32->i32", t_buf, b_buf, 5, 0, 0, 0, 0)
            pcall(vise.native.call, "0x5649534549505431", "i32,buf->", id, p_buf)
            pcall(vise.native.call, "0x5649534554584C31", "u32,buf->b", lbl, w_buf)
            pcall(vise.native.call, "0x5649534554584C30", "u32->b", lbl)
            pcall(vise.native.resolve, "0x56495345484E5431")
        end)
        """
        diags, hashes_checked, _ = self._validate(good_src)
        self.assertEqual(diags, [])
        self.assertEqual(hashes_checked, 9)

        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "0x5649534554584C31", "u32,buf->", lbl, w_buf)
            pcall(vise.native.call, "0x5649534554584C30", "u32->", lbl)
        end)
        """
        bad_diags, _, _ = self._validate(bad_src)
        self.assertEqual(
            [(d.rule, d.native) for d in bad_diags],
            [
                ("vise-native-signature", "VISE::_SET_TEXT_LABEL"),
                ("vise-native-signature", "VISE::_CLEAR_TEXT_LABEL"),
            ],
        )

    def test_vise_builtin_signature_normalization_accepts_tabs_and_aliases(self) -> None:
        src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_SET_TEXT_LABEL", "u32,\tbuffer -> bool", lbl, w_buf)
            pcall(vise.native.call, "VISE::_SET_INTERACTION_PROMPT_TEXT", "i32,\tbuf\t->", id, p_buf)
        end)
        """
        diags, _, _ = self._validate(src)
        self.assertEqual(diags, [])

    def test_buffer_slot_flags_plain_lua_literals_and_allows_buffers(self) -> None:
        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", "Title", [[Body]], 5, 0, 0, 0, 0)
            pcall(vise.native.call, "VISE::_SET_INTERACTION_PROMPT_TEXT", "i32,buf->", id, 'OPEN')
            pcall(vise.native.call, "VISE::_SET_TEXT_LABEL", "u32,buffer->b", lbl, nil)
            pcall(vise.native.call, "VISE::_SET_TEXT_LABEL", "u32,buf->b", lbl, 42)
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["buffer-arg-not-buffer"] * 5)
        self.assertTrue(all(d.severity == "error" for d in diags))

        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", make_buf("Title"), body_buf, 5, 0, 0, 0, 0)
            pcall(vise.native.call, "VISE::_SET_INTERACTION_PROMPT_TEXT", "i32,buf->", id, buffer.create(16))
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_vise_show_hint_seconds_literal_range_checked(self) -> None:
        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", t_buf, b_buf, 0, 0, 0, 0, 0)
            pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", t_buf, b_buf, 60, 0, 0, 0, 0)
            pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", t_buf, b_buf, dur_var, 0, 0, 0, 0)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", t_buf, b_buf, -1, 0, 0, 0, 0)
            pcall(vise.native.call, "0x56495345484E5431", "buf,buf,f32,u32,u32,u32,u32->i32", t_buf, b_buf, 60.5, 0, 0, 0, 0)
        end)
        """
        bad_diags, _, _ = self._validate(bad_src)
        self.assertEqual(
            [(d.rule, d.native) for d in bad_diags],
            [
                ("vise-native-arg-range", "VISE::_SHOW_HINT"),
                ("vise-native-arg-range", "VISE::_SHOW_HINT"),
            ],
        )

    def test_prompt_and_list_menu_helper_native_calls_flagged_in_ui_callbacks(self) -> None:
        bad_src = """
        local Prompt = require("prompt_helpers")
        local ListMenu = require("list_menu_helpers")

        local function draw_menu()
            if vise.ui.button("Open") then
                ListMenu.open({ "One", "Two" })
            end
            if vise.ui.button("Place") then
                Prompt.at(1, 2, 3, "HI")
            end
        end
        vise.ui.on_menu(draw_menu)

        vise.ui.on_hud(function()
            ListMenu.set_enabled(1, false)
            Prompt.remove_all()
        end)
        """
        bad_diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in bad_diags], ["native-in-ui-callback"] * 4)
        self.assertTrue(all(d.severity == "error" for d in bad_diags))

        good_src = """
        local Prompt = require("prompt_helpers")
        local ListMenu = require("list_menu_helpers")

        vise.ui.on_menu(function()
            if ListMenu.is_open() then
                vise.ui.text("Row " .. tostring(ListMenu.highlighted()) .. " enabled=" .. tostring(ListMenu.is_enabled(1)))
            end
        end)

        vise.on_tick(function()
            ListMenu.update()
            Prompt.remove_all()
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_vise_add_text_message_by_name_and_hash(self) -> None:
        good_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_ADD_TEXT_MESSAGE", "u32->b", 0xF26D2F0F)
            pcall(vise.native.call, "0x5649534554584D31", "u32->bool", 0xF26D2F0F)
        end)
        """
        good_diags, hashes_checked, names_checked = self._validate(good_src)
        self.assertEqual(good_diags, [])
        self.assertEqual(hashes_checked, 1)
        self.assertEqual(names_checked, 1)

        bad_src = """
        vise.on_tick(function()
            pcall(vise.native.call, "VISE::_ADD_TEXT_MESSAGE", "u32->", 0xF26D2F0F)
            pcall(vise.native.call, "0x5649534554584D31", "str->b", "msg")
        end)
        """
        bad_diags, _, _ = self._validate(bad_src)
        self.assertEqual(
            [(d.rule, d.native) for d in bad_diags],
            [
                ("vise-native-signature", "VISE::_ADD_TEXT_MESSAGE"),
                ("vise-native-signature", "VISE::_ADD_TEXT_MESSAGE"),
            ],
        )

    def test_gameui_api_typo_and_unknown_members(self) -> None:
        bad_src = """
        vise.on_tick(function()
            vise.game_ui.notice("tip", "Hi", "Body")
            vise.gameui.no_such_fn()
            vise.gameui.phone.not_a_phone_fn()
            vise.gameui.settings.bad_row()
            vise.gameui.radio.bad_station()
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["unknown-gameui-api"] * 5)
        self.assertTrue(all(d.severity == "error" for d in diags))
        self.assertIn("vise.gameui", diags[0].message)

        good_src = """
        vise.on_tick(function()
            if vise.gameui.available() then
                local _s = vise.gameui.status()
                local id = vise.gameui.notice("tip", "Hi", "Body", nil, 5)
                vise.gameui.cancel(id)
                vise.gameui.phone.app_add("demo", "Demo")
                vise.gameui.pause.row_add("Demo")
                local sec = vise.gameui.settings.section_add("Demo")
                vise.gameui.settings.row_add(sec, "Flag", "bool", true)
                local st = vise.gameui.radio.station_add("VISE FM")
                vise.gameui.radio.tile_set(st, "0x1")
            end
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_gameui_invalid_args_kind_seconds_settings_and_zero_keys(self) -> None:
        bad_src = """
        vise.on_tick(function()
            vise.gameui.notice("hint", "T", "B", nil, 5)
            vise.gameui.notice(9, "T", "B", nil, 5)
            vise.gameui.notice("tip", "T", "B", nil, -2)
            vise.gameui.hud(4, "T", "B", nil, -0.5)
            vise.gameui.settings.row_add(1, "Label", "slider", false)
            vise.gameui.settings.row_add(1, "Label", "bool", "yes")
            vise.gameui.page_close("0x0")
            vise.gameui.picture_release(0)
            vise.gameui.phone.wallpaper_set("0x0000000000000000")
            vise.gameui.radio.tile_set(1, "0")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["invalid-gameui-arg"] * 10)
        self.assertTrue(all(d.severity == "error" for d in diags))

        good_src = """
        vise.on_tick(function()
            vise.gameui.notice("toast", "T", "B", nil, 0)
            vise.gameui.notice(0, "T", "B", nil, 5.5)
            vise.gameui.hud(11, "T", "B", nil, 4)
            vise.gameui.settings.row_add(1, "Label")
            vise.gameui.settings.row_add(1, "Flag", "bool", false)
            vise.gameui.settings.row_add(1, "Flag2", 0, 1)
            vise.gameui.page_close("0x1")
            vise.gameui.picture_release("12345")
            vise.gameui.phone.wallpaper_set("0x1")
            vise.gameui.radio.tile_set(1, "0x1")
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_gameui_in_ui_callback_flags_mutators_and_allows_status_reads(self) -> None:
        bad_src = """
        local function draw_hud()
            vise.gameui.notice("tip", "Hi", "Body")
        end
        vise.ui.on_hud(draw_hud)
        vise.ui.on_menu(function()
            if vise.ui.button("Notify") then
                vise.gameui.prompt("Press E")
                pcall(vise.gameui.phone.app_add, "id", "Label")
            end
        end)
        vise.ui.on_render(function()
            vise.gameui.radio.station_add("VISE")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["gameui-in-ui-callback"] * 4)
        self.assertTrue(all(d.severity == "error" for d in diags))

        good_src = """
        vise.ui.on_menu(function()
            if vise.gameui.available() then
                vise.ui.text(vise.gameui.status())
            end
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_memory_read_size_and_swapped_args(self) -> None:
        bad_src = """
        vise.on_tick(function()
            vise.memory.read("0x1000", 0)
            vise.memory.read("0x1000", 4097)
            vise.memory.read("0x1000", 4.5)
            vise.memory.read(16, "0x1000")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual([d.rule for d in diags], ["invalid-memory-read-size"] * 4)
        self.assertTrue(all(d.severity == "error" for d in diags))

        good_src = """
        vise.on_tick(function()
            local _a = vise.memory.read("0x1000", 1)
            local _b = vise.memory.read("0x1000", 4096)
            local _c = vise.memory.read(addr_var, size_var)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])

    def test_asset_api_path_extension_and_font_size_checks(self) -> None:
        bad_src = """
        vise.ui.on_hud(function()
            vise.ui.load_font("fonts/bad.woff2", 18)
            vise.ui.load_font("../escape.ttf", 18)
            vise.ui.load_font("fonts/ok.ttf", 4)
            vise.ui.load_font("fonts/ok.otf", 200)
            vise.ui.draw_image("C:\\abs\\icon.png", 0, 0, 32, 32)
            vise.ui.draw_image("icons/bad.webp", 0, 0, 32, 32)
        end)
        vise.on_tick(function()
            vise.audio.play("/etc/beep.wav")
            vise.audio.play("sfx/music.mp3")
        end)
        """
        diags, _, _ = self._validate(bad_src)
        self.assertEqual(
            [d.rule for d in diags],
            [
                "invalid-font-arg",
                "invalid-font-arg",
                "invalid-font-arg",
                "invalid-font-arg",
                "invalid-image-arg",
                "invalid-image-arg",
                "invalid-audio-arg",
                "invalid-audio-arg",
            ],
        )
        self.assertTrue(all(d.severity == "error" for d in diags))

        good_src = """
        vise.ui.on_hud(function()
            vise.ui.load_font("fonts/inter.ttf", 6)
            vise.ui.load_font("fonts/inter.otf", 128)
            vise.ui.draw_image("examples/game_ui_demo/icon.png", 10, 10, 64, 64)
            vise.ui.draw_image("images/banner.JPEG", 10, 10, 64, 64)
        end)
        vise.on_tick(function()
            vise.audio.play("examples/game_ui_demo/click.wav")
            vise.audio.play("examples/game_ui_demo/track.opus")
            vise.audio.play(dynamic_sound_path)
        end)
        """
        good_diags, _, _ = self._validate(good_src)
        self.assertEqual(good_diags, [])


if __name__ == "__main__":
    unittest.main()
