# GTA VI `1.0.2.1` (Scarlett) — ECS & Engine Architecture Reference

**Target Binary:** `game_scarlett_master.exe` (Xbox Series `1.0.2.1`, PE64)  
**PE Fingerprint:** `ImageBase = 0x140000000` · `SizeOfImage = 0x0B06D000` (`184,995,840` bytes) · `TimeDateStamp = 0x6AF783D4`  
**SHA-256:** `e95020b2fa4a721db3df59fdecf75621730ac559d8835252f6c3b658d5a08993`  
**Verification Standard:** 100% direct static x64 binary analysis (read-only) cross-referenced against all `6,829` native handlers in [`profiles/natives.1.0.2.1.json`](../../profiles/natives.1.0.2.1.json).

> **Companion Machine-Readable Artifacts:**
> - Reproducible ECS extractor: [`scripts/dump-ecs-components.py`](../../scripts/dump-ecs-components.py)
> - Full ECS component & field-offset map: [`docs/re-deep/ecs-components-1.0.2.1.json`](../re-deep/ecs-components-1.0.2.1.json)
> - Binary-proven unnamed native discoveries: [`docs/re-deep/discovered-unnamed-natives.md`](../re-deep/discovered-unnamed-natives.md)
> - Verified Ped, 329-Vehicle, Customization & Leonida Landmark catalog: [`docs/re-deep/scarlett-1.0.2.1-assets.md`](../re-deep/scarlett-1.0.2.1-assets.md)
> - Live Scarlett runtime implementation: [`plugins/vise-menu/src/scarlett_runtime.cpp`](../../plugins/vise-menu/src/scarlett_runtime.cpp) & [`core/src/core_dll.cpp`](../../core/src/core_dll.cpp)

---

## Table of Contents

1. [Script Thread VM (`scrThread`) & Native Handler ABI](#1-script-thread-vm-scrthread--native-handler-abi)
2. [GTA VI `1.0.2.1` Entity-Component System (ECS) Memory Model](#2-gta-vi-1021-entity-component-system-ecs-memory-model)
3. [Documented Ped, Vehicle, Object & Polymorphic Components](#3-documented-ped-vehicle-object--polymorphic-components)
4. [Model & Identifier Hashing (`MurmurHash3_x64_128` vs `JOAAT32`)](#4-model--identifier-hashing-murmurhash3_x64_128-vs-joaat32)
5. [Async Vehicle Creation (`0x04ABE250`) & Raw Vehicle Pool (`0x0ABBE8C8`)](#5-async-vehicle-creation-0x04abe250--raw-vehicle-pool-0x0abbe8c8)
6. [Inventory, Wallet Cash (`0x96F2DE61`) & Weapon Transaction Engine (`0x02EE4C60`)](#6-inventory-wallet-cash-0x96f2de61--weapon-transaction-engine-0x02ee4c60)
7. [Breaking Migrations from GTA V & Legacy Dead Paths](#7-breaking-migrations-from-gta-v--legacy-dead-paths)

---

## 1. Script Thread VM (`scrThread`) & Native Handler ABI

### 1.1 `scrThread` Bytecode Interpreter (`RVA 0x03DE2550`)

All script execution runs inside the `scrThread` VM interpreter at `0x03DE2550` (`void scrThread_interp(scrThread* thread)`), which VISE detours as its script-thread tick hook (`profiles/1.0.2.1.json`, 19-byte prologue `41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC D8 04 00 00`).

Verified `scrThread` struct offsets and interpreter mechanics from `0x03DE2550..0x03DE263C`:

| Offset / Address | Type | Verified Role in `0x03DE2550` |
| :--- | :--- | :--- |
| `scrThread + 0x10` | `uint8_t` | Thread execution state; must equal `1` (`RUNNING`) to enter the VM loop (`cmp byte ptr [rcx+0x10], 1`). |
| `scrThread + 0x48` | `scrCodeFrame*` | Active bytecode frame (`[+0x00]` = PC pointer, `[+0x08]` = frame metadata, `[+0x10]` = local/constant pool). |
| `scrThread + 0x90` | `uint64_t*` | 8-byte script value stack pointer (`sp`); pushed/popped in 8-byte cells. |
| `0x06553900` (`.rdata`) | `void*[]` | VM opcode handler jump table indexed via `imul eax, opcode_u16, 0x3315; movzx ebx, ax; jmp [r12 + rbx*8]`. |
| `0x0615957C` / `0x06178EE0` / `0x0615C660` | SIMD constants | Inline bytecode operand decryption masks (`vpxor`, `vpmovzxbw`, `vpmullw`, `vpshufb`). |

### 1.2 Mandatory Script-Thread TLS Layout (`gs:[0x58]`)

GTA VI script natives and async creation wrappers depend on active title-thread TLS slots initialized before `scrThread_interp` executes (`slot0 = *(uintptr_t*)__readgsqword(0x58)`):

| TLS Offset | Type | Purpose & Binary Proof |
| :--- | :--- | :--- |
| `slot0 + 0x1270` | `void*` | Cached into interpreter frame `[rsp + 0x88]` at `0x03DE25F2`. |
| `slot0 + 0x1454` | `uint32_t` | Active title script thread ID (`0xFFFFFFFF` when off-thread). Checked by VISE's `has_valid_title_thread_tls()` before every live native call. |
| `slot0 + 0x1470` | `void*` | Cached into interpreter frame `[rsp + 0x90]` at `0x03DE25EB`. |
| `slot0 + 0x1478` | `scrThreadResourceMgr*` | Script resource registry (`->+0x148` binary-searched by `0x04BEC380` / `0x0192D3C0` during async ped/object/vehicle creation). |

Invoking gameplay or spawner natives from an external render thread (DX12 `Present`) or worker thread violates these TLS invariants and must be prevented.

### 1.3 `Gta6NativeCallCtx` & Self-Identifying Handler Stubs

Every one of the `6,829` script native handlers in `game_scarlett_master.exe` shares the exact same calling convention:

```cpp
struct Gta6NativeCallCtx {
    uint64_t* args;      // +0x00: pointer to 8-byte script stack argument cells
    uint64_t* result;    // +0x08: pointer to 32-byte-aligned return buffer
    int32_t   arg_count; // +0x10: >= 0 normal call; < 0 triggers embedded hash writeback
    int32_t   reserved;  // +0x14: padding / 0
};
using Gta6NativeHandlerFn = void (*)(Gta6NativeCallCtx* ctx);
```

Annotated disassembly of `ENTITY::GET_ENTITY_COORDS` (`0x6C660BB25792A0F9` @ `0x03C09D00`):

```asm
0x03C09D00: push    rsi
0x03C09D01: push    rdi
0x03C09D02: push    rbx
0x03C09D03: sub     rsp, 0x40
0x03C09D07: cmp     dword ptr [rcx + 0x10], 0   ; arg_count < 0?
0x03C09D0B: mov     rsi, rcx
0x03C09D0E: js      0x143C09D5F                 ; -> writes 64-bit native hash to *args!
0x03C09D10: lea     rdi, [rip + 0x6ECA7C9]      ; global script lock @ 0x0AAD44E0
0x03C09D17: mov     rcx, rdi
0x03C09D1A: call    0x140004B40                 ; AcquireScriptLock(0x0AAD44E0)
0x03C09D1F: mov     rax, qword ptr [rsi]        ; rax = ctx->args
0x03C09D2F: vmovups xmm0, xmmword ptr [rax]     ; unpack 16-byte scrGuid (2 cells)
0x03C09D33: cmp     dword ptr [rax + 0x10], 0   ; unpack bool alive (cell 2)
0x03C09D37: setne   r8b
0x03C09D3B: vmovaps xmmword ptr [rdx], xmm0     ; aligned local copy on stack
0x03C09D3F: call    0x140350100                 ; impl(&outVec, &scrGuid, alive)
0x03C09D44: vmovaps xmm0, xmmword ptr [rbx]     ; load 16-byte Vector3 return
0x03C09D48: mov     rax, qword ptr [rsi + 8]    ; rax = ctx->result
0x03C09D4C: mov     rcx, rdi
0x03C09D4F: vmovups xmmword ptr [rax], xmm0     ; store 16-byte Vector3 to result[0..1]
0x03C09D5A: jmp     0x144D9DAB0                 ; tail-call ReleaseScriptLock(0x0AAD44E0)
; Embedded hash introspection block (reached when arg_count < 0):
0x03C09D5F: mov     rax, qword ptr [rsi]
0x03C09D62: movabs  rcx, 0x6C660BB25792A0F9     ; native's own 64-bit hash
0x03C09D6C: mov     qword ptr [rax], rcx
0x03C09D6F: jmp     0x143C09D10
```

> **Runtime Introspection Trick:** Because every stub checks `cmp dword ptr [rcx + 0x10], 0` (`83 79 10 00`) followed by `js` (`78 rel8` or `0F 88 rel32`) to a `movabs r64, imm64` block, VISE can both verify mapped handler RVAs and discover handlers directly from `.pdata` in memory without relying on fragile hardcoded offsets (`core/src/core_dll.cpp`).

### 1.4 Slot Packing, AVX2 Alignment & the 128-Byte Return Scratch Buffer

GTA VI `1.0.2.1` introduces four critical ABI differences relative to GTA V:

| Data Type | Script Cells | Byte Layout | Alignment / SIMD Requirement |
| :--- | :---: | :--- | :--- |
| `int32_t` / `uint32_t` / `BOOL` / `float` | `1` (`8 B`) | Low 32 bits of 64-bit slot (`vmovss` for `f32`, `cdqe`/`movzx` on return). | 8-byte cell aligned. |
| `uint64_t` / `int64_t` / pointer | `1` (`8 B`) | Full 64-bit value (used by 64-bit model hashes & async spawn handles). | 8-byte cell aligned. |
| **16-byte `scrGuid` (`h`)** | **`2` (`16 B`)** | `{ uint64_t lo; uint64_t hi; }` (`lo == 0 && hi == 0` is invalid). Replaces GTA V's 32-bit `Entity`/`Ped`/`Vehicle` int handles. | Loaded/stored via `vmovups xmmword`. |
| **Packed 16-byte `Vector3` (`v3`)** | **`2` (`16 B`)** | `slot[i] = bits(x) \| (bits(y) << 32)`, `slot[i+1] = bits(z)` (4B zero pad). Replaces GTA V's 3-slot `scrVector` (`24 B`). | **Out-pointers** (e.g., `GET_SHAPE_TEST_RESULT`, `GET_GROUND_Z_AND_NORMAL`) require **`alignas(16)`** because implementations emit aligned **`vmovaps`**. |
| **Multi-Qword Struct Returns** | **`up to 10` (`80 B`)** | Example: `OBJECT::_COMPUTE_OBJECT_PATH_POINT` (`0xFCE6DF4CC56FA9C8` @ `0x04C12850`) emits three 32-byte AVX2 stores: `vmovups ymmword ptr [rax + 0x30], ymm2`, `[rax + 0x20], ymm1`, `[rax], ymm0` (**80 bytes total!**). | **Host `result` buffer MUST be `alignas(32)` and at least 128 bytes (16 qwords)** to satisfy AVX2 `vmovaps`/`vmovups` and prevent stack corruption. |

### 1.5 RADIANS Convention for Heading & Camera Rotation

Unlike GTA V (where entity headings and camera Euler angles were passed in **degrees** `0..360` / `-180..+180`), GTA VI `1.0.2.1` operates directly in **RADIANS**:

| Native | Impl RVA | Binary Proof (`game_scarlett_master.exe`) | Range / Units |
| :--- | :--- | :--- | :--- |
| `ENTITY::GET_ENTITY_HEADING` | `0x02084FA0` | Calls `atan2f([mat+0x44], [mat+0x54])`, adds `+6.283185f` (`0x05FC6F84`) if `< 0` or `-6.283185f` (`0x0615A920`) if `> 2π`. | **`[0, 2π)` radians** |
| `ENTITY::SET_ENTITY_HEADING` | `0x03C27550` | Wraps `xmm1` using `±3.141593f` (`0x05FC6F80` / `0x06159BE0`) and `6.283185f` (`0x05FC6F84`) via `fmodf` (`0x05F40820`). | **`[-π, +π]` radians** |
| `PED::_CREATE_PED_OUTFIT` | `0x04BED74E` | Wraps heading argument (`+0x18`) using `-π / +π / 2π` before constructing `CPedCreationParams`. | **`[-π, +π]` radians** |
| `CAMERA::SET_CAM_ROT` | `0x05BD74D0` -> `0x01B3AEA0` | `EulerToMat` multiplies Euler vector directly by `2/π = 0.6366197f` (`0x06159C48`) and polynomial-evaluates sin/cos in radians (`-π/2 = -1.570796f` @ `0x06159B4C`). Zero degree conversion (`π/180`). | **Radians** |
| `CAMERA::GET_CAM_ROT` | `0x05DAD6F0` -> `0x01B4F1D0` | `MatToEuler` extracts `atan2`/`asin` using `±π/2` (`0x06159BDC`/`0x0615A1A0`) and `±π` (`0x05FC6F80`/`0x06159BE0`). Zero `180/π` scaling. | **Radians** |

```mermaid
flowchart LR
    A["scrThread_interp (0x03DE2550)\nstate == 1, TLS gs:[0x58]->[0]+0x1454"] --> B["VISE Script Tick Detour\nvalidates TLS + builds alignas(32) buffers"]
    B --> C["Gta6NativeCallCtx\n+0x00 args[32]\n+0x08 result[16] (128B AVX2)\n+0x10 arg_count >= 0"]
    C --> D["Native Stub Prologue\ncmp dword [rcx+0x10], 0\njs embedded_hash_writeback"]
    D --> E["Acquire Script Lock\ncall 0x00004B40 (0x0AAD44E0)"]
    E --> F["Unpack Cells\n16B scrGuid / 16B Vec3 (vmovups)\nRadians f32 / u64 model hash"]
    F --> G["Engine Impl Function\nresolves scrGuid -> ECS -> struct fields"]
    G --> H["Store Result & Tail-Unlock\nvmovups xmm/ymm -> [ctx+0x08]\njmp 0x04D9DAB0"]
```

---

## 2. GTA VI `1.0.2.1` Entity-Component System (ECS) Memory Model

GTA VI moves almost all Ped, Vehicle, and Object gameplay state out of monolithic RAGE C++ classes and into a dense, cache-friendly **Entity-Component System (ECS)** backed by contiguous per-component struct pools.

### 2.1 From 16-Byte `scrGuid` to 32-Bit Packed ECS Handle (`entity + 0x9C`)

Script natives pass opaque 16-byte `scrGuid` handles (`{ lo, hi }`), which resolve to an engine `fwExtensibleBase*` pointer and then to the entity's 32-bit packed ECS handle at **`entity + 0x9C`**:

1. **GUID Lookup (`0x004372D0`):** Acquires reader spin-lock on the global handle table (`0x07445E50` / `0x07445E58`) and maps `const scrGuid*` to `fwExtensibleBase*` (or `NULL`).
2. **Type-Checked Resolvers (RTTI via `[vtable + 0x08]`):** Each typed resolver calls `0x004372D0`, then invokes `entity->vtable[1](entity, rtti_hash)`:
   - `ResolveEntity` (`0x007BA630`): RTTI `0x291DD2F1`
   - `ResolveVehicle` (`0x00D35050`): RTTI `0xF820AAA9` (`[entity+0x30] == 2`)
   - `ResolvePed` (`0x0526E340`): RTTI `0x94821659` (`[entity+0x30] == 3`)
   - `ResolveObject` (`0x0133BBD0`): RTTI `0x9CEC50B6` (`[entity+0x30] == 4`)
   - Reverse conversion: `EntityToGuid(void* entity, scrGuid* out, int mode)` at `0x002A6520` (pass `mode = 2` for read-only non-registering lookup, as used by `vise-menu`).
3. **Packed ECS Handle (`*(uint32_t*)(entity + 0x9C)`):**

```text
 31                    22 21        17 16                                  0
+------------------------+------------+-------------------------------------+
|   Upper Flags / Gen    | Domain ID  |        Entity Slot Index            |
|      (10 bits)         |  (5 bits)  |            (17 bits)                |
|     & 0xFFC00000       | & 0x3E0000 |            & 0x0001FFFF             |
|                        | bextr 0x511|          (max 131,071 slots)        |
+------------------------+------------+-------------------------------------+
```

| Domain Name | `domain_id` (`bits 17..21`) | Shifted Tag (`& 0x3E0000`) | `entity+0x30` Type | Static `components_per_entity` RVA | Static `index_table` RVA (`uint16_t*`) | Static `component_pools` RVA (`Span*`) | Unique Components |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **`CVehicleECS`** | `2` | `0x40000` | `2` | `0x0ABBDFE4` | `0x0ABBDFF0` | `0x0ABBE000` | **51** (`0x00..0x32`) |
| **`CPedECS`** | `3` | `0x60000` | `3` | `0x0ABBEECC` | `0x0ABBEED8` | `0x0ABBEEE8` | **77** (`0x00..0x4C`) |
| **`CObjectECS`** | `4` | `0x80000` | `4` | `0x0ABBE024` | `0x0ABBE030` | `0x0ABBE040` | **31** (`0x00..0x1E`) |

### 2.2 Dual-Path Component Lookup Architecture

Direct binary scanning via `scripts/dump-ecs-components.py` reveals **851 total ECS accessor functions** split across **two complementary lookup paths**:

#### Path A — Fast Fixed-Domain Accessors (`494` RVAs across `159` unique components)

Used when the caller statically knows the entity domain (`CVehicleECS`, `CPedECS`, or `CObjectECS`). The compiler emits three distinct accessor shapes:
- **303 Pure Pointer Getters** (`void* GetComponent(uint32_t ecs_handle)`): leaf function returning the component pointer in `rax` (or `NULL`).
- **157 Visitor Dispatchers** (`bool VisitComponent(IVisitor* visitor, uint32_t ecs_handle)`): contiguous dispatch table in `0x03F31000..0x03F35270` (one per component) that resolves the component pointer into `r8` and calls `visitor->vtable[2](visitor, ecs_handle, comp_ptr)`.
- **34 Pool-Index Getters** (`bool TryGetPoolIndex(uint32_t ecs_handle, uint32_t* out_idx)`): resolves the component pointer and computes `(comp_ptr - fwPool->storage) / fwPool->stride`.

Exact x64 lookup sequence (`CVehiclePowertrainComponent` / `CVehicleECS_C12` @ `0x050572A0`):

```asm
0x050572A0: mov   eax, ecx
0x050572A2: and   eax, 0x3E0000                 ; extract 5-bit domain tag
0x050572A7: cmp   eax, 0x40000                  ; must be CVehicleECS (domain 2)
0x050572AC: jne   return_null
0x050572AE: and   ecx, 0x1FFFF                  ; 17-bit entity slot index
0x050572B4: imul  ecx, dword ptr [0x0ABBDFE4]   ; slot * components_per_entity
0x050572BB: mov   rax, qword ptr [0x0ABBDFF0]   ; uint16_t* component_index_table
0x050572C2: add   ecx, 0x12                     ; + local component_id (0x12)
0x050572C5: movzx eax, word ptr [rax + rcx*2]   ; uint16_t dense_idx
0x050572C9: cmp   rax, 0xFFFF                   ; 0xFFFF == component not attached
0x050572CF: je    return_null
0x050572D1: mov   rcx, qword ptr [0x0ABBE000]   ; ComponentPoolSpan* pools
0x050572D8: imul  rax, qword ptr [rcx + 0x128]  ; dense_idx * pools[0x12].elem_stride
0x050572E0: add   rax, qword ptr [rcx + 0x120]  ; + pools[0x12].base
0x050572E7: ret
```

#### Path B — Polymorphic Cross-Domain Accessors (`357` RVAs across `68` global component IDs)

Used by `ENTITY::` and cross-cutting engine code that accepts any entity handle regardless of domain (e.g., `CVisibilityComponent` @ `0x04FF0CE0`, `CVehicleLockComponent` @ `0x000F7490`, polymorphic `CVehicleModComponent` @ `0x04E681D0`):
- **266 Pure Polymorphic Pointer Getters** (`void* GetGlobalComponent(uint32_t ecs_handle)`)
- **91 Polymorphic Event Dispatchers** (`void DispatchComponentEvent(void* ctx, uint32_t ecs_handle)` tail-calling `pool_managers[local_id]->vtable[2]`)

All polymorphic accessors index a global 32-entry domain descriptor array **`g_EcsDomainRegistry`** at **`RVA 0x0ABBF3B0`** (element stride **`0x238`** bytes) using BMI1 **`bextr eax, ecx, 0x511`** (`start = bit 17`, `length = 5 bits`):

```cpp
struct ComponentPoolSpan {
    void*    base;         // +0x00: dense contiguous component array
    uint64_t elem_stride;  // +0x08: sizeof(Component)
};

struct EcsDomainDescriptor {             // stride = 0x238 bytes at RVA 0x0ABBF3B0
    uint8_t            pad0[0x08];
    void**             pool_managers;          // +0x08: IComponentPoolManager*[N]
    uint8_t            pad1[0x04];
    uint32_t           components_per_entity;  // +0x14: row stride in index_table
    uint8_t            pad2[0x08];
    uint16_t*          component_index_table;  // +0x20: [slot * stride + local_id] (0xFFFF = absent)
    uint8_t            pad3[0x08];
    ComponentPoolSpan* component_pools;        // +0x30: [local_id] -> { base, elem_stride }
    uint8_t            global_to_local[0x200]; // +0x38..+0x237: global_id -> local_id (0xFF = unsupported)
};
```

```mermaid
flowchart TD
    G["16-byte scrGuid {lo, hi}"] --> R["scrGuid Resolver (0x004372D0)\nSpin-locked Handle Table 0x07445E50"]
    R --> E["fwExtensibleBase* (CEntity / CPed / CVehicle / CObject)\nRTTI check via [vtable + 0x08]"]
    E --> H["uint32_t ecs_handle = *(u32*)(entity + 0x9C)"]
    H --> SPLIT{"Lookup Mode"}

    SPLIT -->|"Fixed-Domain Fast Path\n(494 RVAs: 0x40000 / 0x60000 / 0x80000)"| F1["Validate (h & 0x3E0000) == domain_tag\nslot = h & 0x1FFFF\nlocal_id = compile-time constant"]
    SPLIT -->|"Polymorphic Cross-Domain Path\n(357 RVAs: bextr 0x511)"| P1["domain_id = (h >> 17) & 0x1F\ndesc = &g_EcsDomainRegistry[domain_id]\n(0x0ABBF3B0 + domain_id * 0x238)"]
    P1 --> P2["local_id = desc->global_to_local[global_id]\n(byte at desc + 0x38 + global_id)\nif local_id == 0xFF return NULL"]

    F1 --> IDX["uint16_t dense_idx =\nindex_table[slot * components_per_entity + local_id]\nif dense_idx == 0xFFFF return NULL"]
    P2 --> IDX
    IDX --> POOL["Component* ptr =\npools[local_id].base + dense_idx * pools[local_id].elem_stride"]
```

### 2.3 Statically Proven Global -> Local Cross-Domain Mappings

Scanning component teardown routines that clear `0xFFFF` in both a static domain index table and `g_EcsDomainRegistry` statically proves these cross-domain equivalences:

| Global Component Tag | `desc` Map Offset | Verified Local Domain Slots | Functional Subsystem |
| :--- | :---: | :--- | :--- |
| **`GlobalECS_G2E`** | `+0x66` | `CVehicleECS_C01`, `CPedECS_C32`, `CObjectECS_C0A` | **Unified Physics / Dynamics / Freeze / Force Component** (`44` polymorphic + `82` fixed natives) |
| **`GlobalECS_G3C`** | `+0x74` | `CVehicleECS_C2C`, `CPedECS_C46`, `CObjectECS_C18` | **Unified Animation / Task / State Machine Component** (`314` combined fixed natives) |
| **`GlobalECS_G40`** | `+0x78` | `CVehicleECS_C1E`, `CObjectECS_C1B` | **Unified Mod / Variation Component** (`CVehicleModComponent`: `0x04E681D0` <-> `0x04E68150`) |
| **`GlobalECS_G10`** | `+0x48` | `CPedECS_C0A` | Transform / Freeze / Visibility Update (`ENTITY::SET_ENTITY_HEADING`, `FREEZE_ENTITY_POSITION`, `SET_ENTITY_VISIBLE`) |
| **`GlobalECS_G31`** | `+0x69` | `CPedECS_C36` | Decals, Blood Damage & Dirt (`PED::_GET_PED_DIRT_LEVEL`, `CLEAR_PED_BLOOD_DAMAGE_BY_ZONE`) |
| **`GlobalECS_G03`** | `+0x3B` | `CPedECS_C14` | Skeleton / Bone Pose (`PED::GET_PED_BONE_COORDS`) |

---

## 3. Documented Ped, Vehicle, Object & Polymorphic Components

Across all `6,829` catalogued script natives in `1.0.2.1`, **`2,261` natives (33.1%)** directly invoke at least one ECS accessor, yielding **`2,100` observed struct field accesses** in [`docs/re-deep/ecs-components-1.0.2.1.json`](../re-deep/ecs-components-1.0.2.1.json).

### 3.1 Top `CPedECS` (`0x60000`, `77` Unique Components)

| Component Tag | Verified / Inferred Subsystem | Primary Getter RVA(s) | Visitor RVA | Natives | Key Observed Field Offsets | Representative Calling Natives |
| :--- | :--- | :--- | :--- | ---: | :--- | :--- |
| **`CPedECS_C46`** | Ped Task / Intelligence / Transport | `0x04DA10F0` | `0x03F32810` | **216** | `+0x60` (DWORD RW), `+0x190` (ptr), `+0x350->+0x68`, `+0x3C3` (bit `0x20`), `+0x3C4` (bit `0x20`), `+0x668->+0x10` | `AITRANSPORT::TASK_EXIT_TRANSPORT`, `PED::IS_PED_RESPONDING_TO_THREAT`, `PED::GET_JACK_TARGET`, `TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION` |
| **`CPedECS_C33`** | **`CPedPlayerControlComponent`** (Player Interaction / Targeting / Focus) | `0x04DA6540`, `0x04FCA320` | `0x03F32FF0` | **149** | `+0xC0C` (DWORD W state hash), `+0x1008` (BYTE flag), `+0x1080->+0xC4` (input/firing), `+0x10C8->+0x1390` (VEC forced aim/zoom), `+0x10E0->+0x28` (suspicion), `+0x10E8->+0xAC`/`+0xBC` (targeting/interaction block) | `PLAYER::SET_PLAYER_FORCED_AIM`, `PLAYER::DISABLE_PLAYER_FIRING`, `PLAYER::_SET_BLOCK_ENTITY_FOR_PLAYER_TARGETING`, `PLAYER::_OVERRIDE_PLAYER_STATE_HASH` |
| **`CPedECS_C47`** | Ped Vehicle Seating & Transport State | `0x007DD600`, `0x04302460` | `0x03F327A0` | **105** | `+0x10` (BYTE/DWORD RW, bit `0x20`), `+0x11` (bit `0x08`), `+0x12` (bit `0x10`) | `AITRANSPORT::IS_PED_ENTERING_TRANSPORT`, `AITRANSPORT::SET_PED_OFF_TRANSPORT_SEAT`, `PLAYER::GET_PLAYERS_LAST_VEHICLE` |
| **`CPedECS_C40`** | Ped Perception, Targeting & Ragdoll Flags | `0x007DF620`, `0x04EF6280` | `0x03F32AB0` | **84** | `+0x10` (DWORD RW), `+0x1C` (DWORD W mode), `+0x158` (DWORD W perception profile), `+0x194` (DWORD R entity knowledge) | `PED::CLEAR_RAGDOLL_BLOCKING_FLAGS`, `PED::_SET_PED_PERCEPTION_PROFILE`, `ENTITY::SET_ENTITY_CAN_BE_TARGETED_WITHOUT_LOS` |
| **`CPedECS_C25`** | Ped Speech, Drunkenness & Ambient State | `0x04FA1860` | `0x03F33610` | **72** | `+0x23` (BYTE W), `+0x38`/`+0x3C` (F32 RW), `+0xE40` (QWORD RW, bit `0x20`) | `AUDIO::PLAY_PED_AMBIENT_SPEECH_NATIVE`, `AUDIO::SET_PED_IS_DRUNK`, `PED::_IS_PED_CLIMBING_LADDER` |
| **`CPedECS_C20`** | Ped Core Config Flags, Money & Modifiers | `0x007E0980`, `0x04EDA820` | `0x03F33840` | **69** | `+0x10`..`+0x13` (packed flag bits), `+0x14` (DWORD RW) | `PED::GET_PED_MONEY`, `PED::SET_PED_IS_IGNORED_BY_AUTO_OPEN_DOORS`, `LAW::_BLOCK_PED_CRIME_TYPE` |
| **`CPedECS_C4A`** | Ped Law / Wanted / Crime Tracker | `0x007E0720`, `0x00D01E10` | `0x03F32650` | **63** | `+0x0` (DWORD R), `+0x10` (DWORD RW, bits `0x08`/`0x10`), `+0x9C` (DWORD R) | `LAW::GET_WANTED_SCORE`, `LAW::REPORT_CRIME`, `LAW::SUPPRESS_CRIME_THIS_FRAME`, `PLAYER::CLEAR_PLAYER_WANTED_LEVEL` |
| **`CPedECS_C2C`** | Ped Locomotion & Motion Blend Ratio | `0x04D9F7C0` | `0x03F33300` | **58** | `+0x14`/`+0x18` (DWORD R), `+0x16C`/`+0x174` (DWORD), `+0x14E8`/`+0x14E9` (BYTE W min/max move blend) | `ENTITY::SET_ENTITY_HEADING`, `PED::FORCE_PED_MOTION_STATE`, `PED::SET_PED_MAX_MOVE_BLEND_RATIO` |
| **`CPedECS_C12`** | Ped Archetype, Health Segments & Personality | `0x00BB8540`, `0x04E59150` | `0x03F33E60` | **55** | `+0x18` (ptr), `+0x88->+0x118` (DWORD R), `+0x15C` (WORD RW personality/loot) | `ENTITY::SET_ENTITY_HEALTH`, `PED::_SET_PED_PERSONALITY`, `PED::_SET_PED_HEALTH_SEGMENT_ENABLED` |
| **`CPedECS_C0F`** | Ped Combat Attributes & Accuracy | `0x007E12E0`, `0x04EDB7B0` | `0x03F33FB0` | **54** | `+0x1040`/`+0x1058` (DWORD RW), `+0x15D5` (bit `0x08`), `+0x15E8` (DWORD R), `+0x1A24` (BYTE R) | `PED::GET_COMBAT_FLOAT`, `PED::GET_PED_ACCURACY`, `PED::GET_PED_COMBAT_MOVEMENT`, `PED::GET_PED_COMBAT_RANGE` |
| **`CPedECS_C26`** | **`CPedInventoryComponent`** | `0x004DD490`, `0x007DD900` | `0x03F335A0` | **53** | **`+0x18` (`CInventory*`)**, `+0x40` (ptr), `+0x50` (QWORD RW), `+0x58` (DWORD R) | `INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED`, `PED::_LOAD_PED_ITEM_INTERACTION`, `MOBILE::_CREATE_MOBILE_PHONE_FOR_PED_WITH_PARAMS` |
| **`CPedECS_C4B`** | Ped Weapon / Armour / Damage Handling | `0x00550F20`, `0x04F3A1D0` | `0x03F325E0` | **36** | `+0x44` (bit `0x08`), `+0x1420` (ptr), `+0x1454` (bit `0x20`), `+0x1458` (ptr), `+0x1460` (DWORD R) | `PED::APPLY_DAMAGE_TO_PED`, `PED::SET_PED_COMBAT_ATTRIBUTES`, `PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART` |

### 3.2 Top `CVehicleECS` (`0x40000`, `51` Unique Components)

| Component Tag | Verified / Inferred Subsystem | Primary Getter RVA(s) | Visitor RVA | Natives | Key Observed Field Offsets | Representative Calling Natives |
| :--- | :--- | :--- | :--- | ---: | :--- | :--- |
| **`CVehicleECS_C2C`** | Vehicle Animation & Interaction State | `0x04C36940`, `0x04FE39F0` | `0x03F312A0` | **87** | `+0x10` (bit `0x02`), `+0x60` (DWORD RW), `+0x78`/`+0x80`/`+0x88` (ptrs) | `ENTITY::IS_ENTITY_PLAYING_ANIM`, `ENTITY::STOP_ENTITY_ANIM`, `ENTITY::FORCE_ENTITY_AI_AND_ANIMATION_UPDATE` |
| **`CVehicleECS_C01`** | Vehicle Physics / Water / Rollover (`GlobalECS_G2E`) | `0x01345CA0`, `0x038E1E80` | `0x03F32510` | **42** | `+0x9C` (DWORD R), `+0x220` (DWORD RW HD/clearance), `+0x224` (bit `0x04` rollover/tipped) | `ENTITY::IS_ENTITY_IN_WATER`, `VEHICLE::_IS_VEHICLE_ROLLED_OVER`, `VEHICLE::SET_FORCE_HD_VEHICLE` |
| **`CVehicleECS_C1E`** | **`CVehicleModComponent`** (`GlobalECS_G40`) | `0x04E68150` | `0x03F318C0` | **36** | **`+0x2E0` (u32 fitted mod kit hash)**, `+0x324` (DWORD R roof/convertible), `+0x4E9` (BYTE RW) | `VEHICLE::SET_VEHICLE_MOD_KIT`, `VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE`, `VEHICLE::_GET_MOD_KIT_ITEMS`, `VEHICLE::IS_VEHICLE_A_CONVERTIBLE` |
| **`CVehicleECS_C11`** | Vehicle AI / Traffic / Waypoint Navigation | `0x04E24670`, `0x04F3F580` | `0x03F31E70` | **34** | `+0x10`/`+0x14`/`+0x18` (DWORD RW flags), `+0x30` (ptr) | `TASK::GET_VEHICLE_WAYPOINT_TARGET_POINT`, `VEHICLE::IS_VEHICLE_STOPPED_AT_TRAFFIC_LIGHTS`, `VEHICLE::SET_VEHICLE_IS_RACING` |
| **`CVehicleECS_C0C`** | Vehicle Kinematics / Burnout / Convertible Roof | `0x04EC2D10` | `0x03F320A0` | **33** | `+0x10`/`+0x20` (ptrs), `+0x1C`/`+0x28`/`+0x5C` (DWORD R) | `VEHICLE::BRING_VEHICLE_TO_HALT`, `VEHICLE::IS_VEHICLE_IN_BURNOUT`, `VEHICLE::LOWER_CONVERTIBLE_ROOF` |
| **`CVehicleECS_C2D`** | Vehicle Towing, Trailer & Cargobob Attachment | `0x00AE2F70`, `0x04E4F2E0` | `0x03F31230` | **31** | `+0x10` (DWORD RW towing flags), `+0xD8->+0x130`/`+0x298` (attached entity state) | `VEHICLE::ATTACH_VEHICLE_TO_TRAILER`, `VEHICLE::ATTACH_VEHICLE_TO_CARGOBOB`, `VEHICLE::SET_VEHICLE_DISABLE_TOWING` |
| **`CVehicleECS_C0F`** | Vehicle Doors, Hinges & Lock Status | `0x00AE2BE0`, `0x04F1BF10` | `0x03F31F50` | **31** | `+0x24` (DWORD R), `+0x30` (ptr), `+0x551`/`+0x554` (BYTE W), `+0x844` (BYTE R) | `VEHICLE::GET_NUMBER_OF_VEHICLE_DOORS`, `VEHICLE::GET_VEHICLE_DOOR_ANGLE_RATIO`, `VEHICLE::GET_VEHICLE_INDIVIDUAL_DOOR_LOCK_STATUS` |
| **`CVehicleECS_C12`** | **`CVehiclePowertrainComponent`** (Engine & Nitrous) | `0x00A57F00`, `0x050572A0` | `0x03F31E00` | **30** | `+0x10`..`+0x12` (engine flags), **`+0xA4` (`f32` nitrous level)**, **`+0xA8` (`f32` nitrous capacity)**, **`+0xAC` (`u8` nitrous active)** | `VEHICLE::GET_IS_VEHICLE_ENGINE_RUNNING`, `VEHICLE::_HAS_NITROUS`, `VEHICLE::IS_NITROUS_ACTIVE`, `VEHICLE::_SET_NITROUS_LEVEL`, `VEHICLE::_OVERRIDE_NITROUS_CAPACITY` |
| **`CVehicleECS_C32`** | Vehicle Wheels, Suspension & Surface Contact | `0x0515D910` | `0x03F31000` | **27** | `+0x10` (DWORD RW, bit `0x20`), `+0x11` (bit `0x04`), `+0x28` (ptr) | `ANIMSCRIPT::_ANIMSCRIPT_GET_SUSPENSION_COMPRESSION`, `ANIMSCRIPT::_ANIMSCRIPT_GET_VEHICLE_WHEEL_RADIUS`, `ENTITY::IS_ENTITY_TOUCHING_ENTITY` |
| **`CVehicleECS_C1C`** | Vehicle Lighting, Headlights & Sirens | `0x04E9DBE0` | `0x03F319A0` | **26** | `+0x60` (BYTE RW siren audio/state), `+0x61` (BYTE RW, bit `0x02`), `+0x62` (BYTE R), `+0x63` (BYTE RW lights enable), `+0x6C` (DWORD R) | `VEHICLE::IS_VEHICLE_SIREN_ON`, `VEHICLE::IS_VEHICLE_SIREN_AUDIO_ON`, `VEHICLE::SET_VEHICLE_FULLBEAM`, `VEHICLE::_SET_EMERGENCY_VEHICLE_SIREN_STATE` |
| **`CVehicleECS_C30`** | Boat Anchoring & Buoyancy | `0x00637F70`, `0x04F80AF0` | `0x03F310E0` | **16** | `+0x5B4` (F32 R), `+0x630` (DWORD RW), `+0x669` (BYTE RW), `+0x6A8` (F32 W), `+0x7E8` (bit `0x01`) | `VEHICLE::IS_BOAT_ANCHORED`, `VEHICLE::SET_BOAT_ANCHOR`, `VEHICLE::SET_BOAT_REMAINS_ANCHORED_WHILE_PLAYER_IS_DRIVER` |
| **`CVehicleECS_C16`** | Vehicle Dirt, Mud & LOD / Respray | `0x04EC8C40` | `0x03F31C40` | **15** | `+0x10` (bit `0x80`), `+0x1C`/`+0x24`/`+0x38` (F32 W), `+0x42` (BYTE RW mud/dirt) | `VEHICLE::SET_VEHICLE_DIRT_LEVEL`, `VEHICLE::GET_VEHICLE_DIRT_LEVEL`, `VEHICLE::_RESET_ALL_VEHICLE_DIRT` |

### 3.3 Top `CObjectECS` (`0x80000`, `31` Unique Components)

| Component Tag | Verified / Inferred Subsystem | Primary Getter RVA(s) | Visitor RVA | Natives | Key Observed Field Offsets | Representative Calling Natives |
| :--- | :--- | :--- | :--- | ---: | :--- | :--- |
| **`CObjectECS_C1D`** | Pickups, Fishing Tackle & Weapon Lights | `0x00A32E80`, `0x04EAA5C0` | `0x03F34630` | **34** | `+0x14` (DWORD R), `+0x1F08` (ptr), `+0x1FD8` (DWORD W), `+0x2010`/`+0x2018` (ptrs) | `OBJECT::_GET_FISHING_LINE_DATA`, `OBJECT::_REMOVE_ALL_PORTABLE_PICKUPS`, `ENTITY::_SET_CARRIABLE_PICKUP_LIGHT` |
| **`CObjectECS_C0B`** | Object Item Metadata & Shatter/Detach | `0x00ADFB80`, `0x04FA4A90` | `0x03F34E10` | **23** | `+0x18`/`+0x28` (QWORD), `+0x2A` (bit `0x10`), `+0x2B` (bit `0x04`), `+0x30` (BYTE RW) | `ENTITY::_FORCE_SHATTER_ENTITY`, `ENTITY::_GET_OBJECT_ITEM_HASH`, `ENTITY::_SET_ENTITY_INTERACTION_DETACH_MODE` |
| **`CObjectECS_C05`** | World Door Entity Control | `0x00A29810`, `0x04FBBE70` | `0x03F35090` | **22** | `+0x40->+0x10` (ptr), `+0x7E` (BYTE R), `+0x90` (BYTE W), `+0x97` (bit `0x10` RW) | `OBJECT::_GET_DOOR_ENTITY_HEALTH`, `OBJECT::_OVERRIDE_DOOR_SPEED`, `OBJECT::_GET_DOOR_ENTITY_FLAG` |
| **`CObjectECS_C0A`** | Object Physics & Ground Placement (`GlobalECS_G2E`) | `0x04DD11E0` | `0x03F34E80` | **20** | `+0x14C` (DWORD RW), `+0x258` (F32 RW), `+0x304` (DWORD RW), `+0x305` (bit `0x10`) | `OBJECT::PLACE_OBJECT_ON_GROUND_PROPERLY`, `OBJECT::SET_ACTIVATE_OBJECT_PHYSICS_AS_SOON_AS_IT_IS_UNFROZEN`, `OBJECT::_ACTIVATE_OBJECT_BUOYANCY` |
| **`CObjectECS_C13`** | Rope Physics Attachment | `0x053C0100` | `0x03F34A90` | **16** | `+0x18->+0x54`/`+0x58`/`+0xE4`/`+0x220` | `PHYSICS::_ROPE_CREATE`, `PHYSICS::_ROPE_ADD_ATTACHMENT`, `PHYSICS::_ROPE_BREAK`, `PHYSICS::_ROPE_DELETE` |
| **`CObjectECS_C18`** | Object Animation (`GlobalECS_G3C`) | `0x04F031D0`, `0x051E0C20` | `0x03F34860` | **11** | `+0x19`/`+0x1F` (bit `0x01`), `+0x70`/`+0x78` (ptrs) | `ENTITY::IS_ENTITY_PLAYING_ANIM`, `ENTITY::STOP_ENTITY_ANIM`, `ENTITY::GET_ENTITY_ANIM_CURRENT_TIME` |
| **`CObjectECS_C1A`** | Spline / Object Path Controller | `0x00A330E0`, `0x04EEA0C0` | `0x03F34780` | **2** | `+0x30`/`+0x34` (F32 R), `+0xCB8` (ptr), `+0xCC0`/`+0xCC8` (DWORD R) | `OBJECT::_COMPUTE_OBJECT_PATH_POINT` (80-byte AVX2 return!), `OBJECT::_GET_TOTAL_PATH_LENGTH_OF_OBJECT` |

### 3.4 Top Polymorphic `GlobalECS` Components (`0x0ABBF3B0`, `68` Global IDs)

| Global Tag | Map Off | Known / Inferred Role | Primary Getter RVA(s) | Natives | Key Observed Fields |
| :--- | :---: | :--- | :--- | ---: | :--- |
| **`GlobalECS_G15`** | `+0x4D` | Entity Health, Damage & Air/Destroyed State | `0x0015F2F0`, `0x03F36CB0` | **123** | `+0x13` (bit `0x04` RW, `0x0C` W), `+0x14` (bit `0x80` R) |
| **`GlobalECS_G3F`** | `+0x77` | **`CVehicleLockComponent`** / Transport Seat & Lock Config | `0x000F7490`, `0x0015CB80` | **95** | `+0x10` (DWORD RW), `+0x11` (bit `0x01`), `+0x14` (bits `0x40`/`0x80`) |
| **`GlobalECS_G22`** | `+0x5A` | Entity Interaction Contexts & Blips | `0x00A0AA60`, `0x014D4030` | **59** | `+0x0C`/`+0x10` (DWORD R), `+0x18` (ptr) |
| **`GlobalECS_G2E`** | `+0x66` | Unified Physics (`CVehicleECS_C01` / `CPedECS_C32` / `CObjectECS_C0A`) | `0x00152520`, `0x007CBAF0` | **44** | `+0x10` (DWORD R, mask `0x03`), `+0x1A` (bit `0x20`) |
| **`GlobalECS_G21`** | `+0x59` | Carriable Entity Sockets & Loot Override | `0x00751D70`, `0x016210F0` | **43** | `+0x10` (DWORD RW, bit `0x20`), `+0x12` (mask `0xC0`), `+0x14` (bit `0x01`) |
| **`GlobalECS_G1D`** | `+0x55` | **`CVisibilityComponent`** | **`0x04FF0CE0`** | **1** | **`+0x28` (`uint8_t` visibility flags; bit `0x02` = neighbor visibility flag preserved by VISE)** |
| **`GlobalECS_G29`** | `+0x61` | Fragment Bone Breakage | `0x00159AA0`, `0x03F36170` | **21** | `+0x18->+0x10` (DWORD R), `+0x18->+0x170`/`+0x1A8` (ptrs) |
| **`GlobalECS_G35`** | `+0x6D` | Entity Faction & Crime Rules | `0x0015EDD0`, `0x00C7FF90` | **21** | `+0x14` (DWORD RW), `+0x28` (DWORD RW), `+0x40` (ptr) |
| **`GlobalECS_G40`** | `+0x78` | **`CVehicleModComponent`** (`CVehicleECS_C1E` / `CObjectECS_C1B`) | **`0x04E681D0`** | **4** | Shared layout with `CVehicleECS_C1E` (`+0x2E0` kit hash) |

---

## 4. Model & Identifier Hashing (`MurmurHash3_x64_128` vs `JOAAT32`)

GTA VI `1.0.2.1` splits hashing into **two distinct algorithms** depending on subsystem:

### 4.1 64-Bit Model Hashing (`0x04F66DE0` via Dispatcher `0x04F66800`)

Engine string-to-64-bit-hash resolution flows through `0x04F66800(uint32_t namespace_id, const char* str)`, which indexes the hash-namespace table at `0x099FED30` (stride `0x58`, function pointer at `+0x28`). Namespace `5` (models & arbitrary string hashes, also exposed by `MISC::_GET_ARBITRARY_STRING_HASH` `0xE6F5EF355D60987E`) dispatches to **`0x04F66DE0`**:

- **Algorithm:** Case-insensitive **`MurmurHash3_x64_128`** with `seed = 0`, `C1 = 0x87C37B91114253D5`, `C2 = 0x4CF5AD432745937F`.
- **Normalization LUT (`0x065B23B0`):** Lowercases ASCII `A-Z -> a-z` and normalizes backslash `\ -> /` on every input byte prior to block mixing.
- **64-Bit Output Folding:** Returns the **low 64 bits after final addition**: `(fmix64(h1 ^ len + (h2 ^ len)) + fmix64((h2 ^ len) + (h1 ^ len) + (h2 ^ len))) & 0xFFFFFFFFFFFFFFFF` (equivalently standard MurmurHash3_x64_128 `out[0]` = `h1 += h2; h2 += h1; h1 = fmix64(h1); h2 = fmix64(h2); h1 += h2; return h1;`).
- **Binary Verification:** `0 / 329` mismatches against every vehicle model hash embedded in `game_scarlett_master.exe` (`docs/re-deep/scarlett-1.0.2.1-assets.md`).

### 4.2 32-Bit Jenkins One-At-A-Time (`0x04FC21D0`)

Classic case-insensitive ASCII `JOAAT32` (`MISC::GET_HASH_KEY` `0x36D40BF6D8EA1B16` @ `0x03E85A60` -> `0x04FC21D0`) remains in use for non-model engine identifiers.

### 4.3 Algorithm Selection Matrix (`1.0.2.1`)

| Subsystem / Consumer | Hash Algorithm | Width | Binary Proof |
| :--- | :--- | :---: | :--- |
| `CModelInfo::GetBaseModelInfoFromHashKey` (`0x000BF810`) & `[CBaseModelInfo+0x60]` | **`MurmurHash3_x64_128` low64** | `64-bit` | `ENTITY::GET_ENTITY_MODEL` returns full `qword [archetype+0x60]`; `STREAMING::IS_MODEL_VALID` passes `u64` directly to `0x000BF810`. |
| `VEHICLE::CREATE_VEHICLE` (`0x04A80260`), `VehicleCreateSubmit` (`0x04ABE250`), `PED::_CREATE_PED_OUTFIT` (`0x04BC8DC0`), `OBJECT::CREATE_OBJECT` (`0x04C129C0`) | **`MurmurHash3_x64_128` low64** | `64-bit` | E.g. `comet7` = `0xF061C09618DF81F2`, `a_c_alligator_01` = `0xE16499EB1B7A6734`. |
| Inventory Item Definitions, Currencies, Weapons, Mod Items, Paint Items, Weather, Bones, Stats | **`JOAAT32`** | `32-bit` | Cash item def `0x96F2DE61`, currency `0x7C407083`, `CHASSIS` `0xD418625E`, `SKEL_PELVIS` `0x8133DE19`, `DefaultGameMode` `0x31B22B23`. |
| Protagonist Audio / Character IDs (`player_jason` / `player_lucia`) | **Both** (`JOAAT32` in C++ switch + `MM3-64` for model) | `32/64-bit` | `0x00A28898`: `0xC0000003` -> `0x072B3FF4` (`player_jason`), `0xC0000002` -> `0xD058819F` (`player_lucia`). |

---

## 5. Async Vehicle Creation (`0x04ABE250`) & Raw Vehicle Pool (`0x0ABBE8C8`)

In GTA VI `1.0.2.1`, `VEHICLE::CREATE_VEHICLE` (`0xE964952958DEF7B3` @ `0x04A80260`) is **asynchronous**: it copies a `0x60`-byte parameter block + trailing async handle/resource ID and returns a **1-slot `u64` async request handle** (not an immediately usable 16-byte `scrGuid` vehicle handle).

For deterministic, synchronous-feeling spawning without requiring a script-owned async callback table, VISE directly submits the engine's **`0xC0`-byte `VehicleCreateRequest`** to **`0x04ABE250`** and resolves the spawned vehicle by diffing the raw vehicle entity pool at **`0x0ABBE8C8`**:

### 5.1 `VehicleCreateRequest` (`0xC0` bytes, `alignas(16)`)

Verified in `0x04ABE250` (`uint32_t SubmitVehicleCreate(VehicleCreateRequest* req, const void* callbacks_12ptrs, int* out_status)`):

```cpp
struct alignas(16) VehicleCreateRequest {
    uint64_t     model;            // +0x00: 64-bit MurmurHash3 model key (MI_TYPE_VEHICLE == 5)
    uint32_t     random_type;      // +0x08: 0 for explicit model
    uint32_t     reserved0;        // +0x0C
    void*        variation;        // +0x10: optional variation struct ptr (NULL)
    uint32_t     variation_hash;   // +0x18: 0
    int32_t      region;           // +0x1C: -1 for default
    ScarlettVec3 position;         // +0x20: 16B packed { x, y, z, 0.0f } (bounds-checked by 0x04AB8720)
    float        heading;          // +0x30: RADIANS
    float        ground_offset;    // +0x34: 0.0f
    uint8_t      flags[0x18];      // +0x38..+0x4F: flags[+0x02 (0x3A)]=1, flags[+0x0D (0x45)]=1
    float        tuning;           // +0x50
    float        placement_radius; // +0x54: e.g. 3.0f
    uint64_t     reserved1;        // +0x58
    uint32_t     mod_capacity;     // +0x60: 9 (inline_mods capacity)
    uint32_t     mod_count;        // +0x64: 0..9
    uint32_t*    mods;             // +0x68: points to inline_mods
    uint32_t     inline_mods[9];   // +0x70..+0x93: optional 32-bit shop mod item hashes
    uint32_t     reserved2[3];     // +0x94..+0x9F
    ScarlettVec3 rotation;         // +0xA0: 16B packed Euler rotation (radians)
    uint32_t     script_hash;      // +0xB0
    int32_t      source_index;     // +0xB4: -1
    float        extra_tuning;     // +0xB8
    uint32_t     reserved3;        // +0xBC
};
static_assert(sizeof(VehicleCreateRequest) == 0xC0);
```

Execution stages inside `0x04ABE250`:
1. Zeroes `*out_status = 0`, validates streaming readiness (`0x04AB85F0`), world coordinate bounds (`0x04AB8720`), and model type == `5` (`0x04AB8800`).
2. Initializes a stack-local `CVehicleCreationParams` (`0x05285AB0`), transfers flags (`+0x691/+0x693/+0x694/+0x696`, `+0x730 = 0x10`) and `source_index` (`+0xB4`), and enqueues creation.
3. On acceptance, sets **`*out_status = 5`** and returns a non-`0xFFFFFFFF` `request_id`.

### 5.2 Raw Vehicle Entity Pool (`0x0ABBE8C8`, `0x38`-Byte Header)

```cpp
struct RawVehiclePool {            // pointed to by *(uintptr_t*)(base + 0x0ABBE8C8)
    uintptr_t storage;             // +0x00: contiguous entity array (slot i @ storage + i * stride)
    uint32_t  stride;              // +0x08: 0x100 bytes per CVehicle stub
    uint32_t  capacity;            // +0x0C: max vehicle slots (<= 16384)
    uint32_t  used;                // +0x10: active count
    uint32_t  reserved;            // +0x14
    uintptr_t pages;               // +0x18
    uint64_t  free_head;           // +0x20: lock-free freelist head
    uintptr_t slots;               // +0x28: uint32_t[capacity] slot state/generation array
    uint32_t  mask;                // +0x30: 0x0001FFFF (17-bit free sentinel mask)
    uint32_t  padding;             // +0x34
};
static_assert(sizeof(RawVehiclePool) == 0x38);
```

```mermaid
sequenceDiagram
    participant Mod as VISE Runtime (Script Thread)
    participant Pool as RawVehiclePool (0x0ABBE8C8)
    participant Creator as VehicleCreateSubmit (0x04ABE250)
    participant Guid as EntityToGuid (0x002A6520)

    Mod->>Pool: 1. Snapshot slots[0..capacity-1] before submit
    Mod->>Creator: 2. Submit 0xC0-byte VehicleCreateRequest (MM3-64 model, Vec3, heading rad)
    Creator-->>Mod: 3. Returns request_id != 0xFFFFFFFF & *out_status == 5
    loop Subsequent Script Ticks
        Mod->>Pool: 4. Diff slots[i] != before[i]
        Mod->>Pool: 5. Verify [entity+0x30]==2 & [*(entity+0x20)+0x60]==model_hash
        Mod->>Guid: 6. Convert entity_addr -> 16-byte scrGuid (mode=2)
        Guid-->>Mod: 7. Validate DOES_ENTITY_EXIST & distance <= 25m
    end
```

---

## 6. Inventory, Wallet Cash (`0x96F2DE61`) & Weapon Transaction Engine (`0x02EE4C60`)

GTA VI replaces GTA V's flat `STAT_SET_INT(SP0_TOTAL_CASH)` / `GIVE_WEAPON_TO_PED` patterns with an ECS-backed **Item Inventory & Transaction Engine** anchored on **`CPedECS_C26`** (`CPedInventoryComponent`).

### 6.1 Resolving a Ped's `CInventory*` via `CPedECS_C26`

Verified directly in `0x02EDE700` (`GetLocalPlayerInventory`) and `0x004DD470` (`GetInventoryByEntityId`):

```asm
; GetLocalPlayerInventory (0x02EDE700):
mov  rax, qword ptr [0x0AB56E38]   ; g_LocalPlayerPed (CPed*)
test rax, rax
je   return_null
mov  ecx, dword ptr [rax + 0x9C]   ; 32-bit packed ECS handle
jmp  0x1404DD470                   ; GetInventoryByEntityId(ecs_handle)

; GetInventoryByEntityId (0x004DD470):
call 0x1404DD490                   ; CPedECS_C26 pointer getter! (domain 0x60000, comp 0x26)
test rax, rax
je   return_null
mov  rax, qword ptr [rax + 0x18]   ; return comp->inventory (CInventory*)
ret
```

### 6.2 Wallet Cash Lookup & Mutation (`0x96F2DE61` / `0x7C407083`)

1. Acquire `CInventory* inv` via `0x02EDE700()`.
2. Resolve the cash item definition pointer via `0x03338D40(0x96F2DE61)` (`kCashItemDefHash`).
3. Populate a `0x60`-byte `alignas(16)` `InventoryFindCtx` (`+0x00` `InventoryItemLayout** out_item`, `+0x0C` `name_hash = 0x7C407083`, `+0x50` `callback = base + 0x02EB7310`) and call `InventoryForEach` (`0x02EB7360(inv, def, &ctx)`).
4. Read or write the signed 64-bit balance directly at **`InventoryItemLayout + 0x18`** (`int64_t quantity`).

### 6.3 Weapon Acquisition Transaction Queue (`0x02EE4C60`)

Single-weapon grants enqueue a `0x90`-byte `WeaponAcquireRequest` into the ped's inventory transaction queue at **`inv + 0x190`** via **`0x02EE4C60(inv + 0x190, &tx_id, &req, empty_callbacks_13qwords)`**:

| Offset | Type | Required Value / Semantics (`0x02EE4C60`) |
| :--- | :--- | :--- |
| `+0x28` | `uint64_t` | `slot_override = 0x0000000100000001ULL` (checked at `0x02EE4CAC`) |
| `+0x64` | `uint32_t` | `weapon_key` (32-bit JOAAT weapon item key) |
| `+0x70` | `uint32_t` | `reason = 0xE5191663` (passed into transaction header at `0x02EE4CEF`) |
| `+0x74` | `uint32_t` | `ammo_quantity` (sign-extended `movsxd r9` at `0x02EE4CE0`) |
| `+0x78` | `uint32_t` | `slot_key = 0xA1212100` (weapon equip slot hash) |
| `+0x80..+0x87` | `uint8_t[8]` | Transaction flags (`+0x81` inverted into `0x02EBDAB0`) |

Success is confirmed when `tx_id != *(uint32_t*)(base + 0x0AB3CD80)` (the global invalid-transaction sentinel).

```mermaid
flowchart LR
    P["CPed* (Local @ 0x0AB56E38\nor ResolvePed 0x0526E340)"] --> H["ecs_handle = *(u32*)(ped + 0x9C)"]
    H --> C26["CPedECS_C26 Getter (0x004DD490)\nvia GetInventoryById (0x004DD470)"]
    C26 --> INV["CInventory* = *(void**)(comp + 0x18)"]

    INV -->|"Wallet Cash Path"| DEF["ItemDefLookup (0x03338D40)\nhash = 0x96F2DE61"]
    DEF --> FOREACH["InventoryForEach (0x02EB7360)\nfilter = 0x7C407083, cb = 0x02EB7310"]
    FOREACH --> QTY["InventoryItemLayout + 0x18\nint64_t quantity (read/write)"]

    INV -->|"Weapon Acquire Path"| TX["WeaponTxSubmit (0x02EE4C60)\nqueue = inv + 0x190\n0x90B WeaponAcquireRequest"]
    TX --> CHECK["Validate tx_id != *(u32*)0x0AB3CD80"]
```

---

## 7. Breaking Migrations from GTA V & Legacy Dead Paths

Mod authors porting scripts or trainers from GTA V frequently hit silent no-ops or crashes because several classic GTA V APIs were either stripped, hollowed out, or replaced by ECS-driven equivalents in GTA VI `1.0.2.1`.

### 7.1 `PLAYER::SET_PLAYER_MODEL` (`0x895CEAF912BFC7FF`) — Write-Only Dead Queue

- **Handler RVA:** `0x044FCDC0` | **Impl RVA:** `0x0451BDA0`
- **What the Binary Actually Does:** Unpacks `(u8 playerIndex, u64 modelHash, BOOL flag)` and appends a `0x18`-byte entry into a 16-slot ring buffer at **`0x06D31698..0x06D31820`** (`writeIdx` @ `0x06D31818`, `readIdx` @ `0x06D3181C`, `count` @ `0x06D31820`), dropping writes once `count > 15`.
- **Why It Never Works:** An exhaustive `.text` RIP-relative and 32-bit RVA xref scan proves **zero consumers read `0x06D31698..0x06D31820`** — only two producers (`0x0451BDA0` and unreferenced `0x0451D160`) exist in `game_scarlett_master.exe`.
- **Working `1.0.2.1` Replacements:**
  - `PLAYER::CHANGE_PLAYER_PED` (`0xF4F8302A9720DDC6` @ `0x0445C5A0`, `i32,h,b,b->`) -> live `0x02DE6450`
  - `PLAYER::_CHANGE_PLAYER_TO_PED` (`0x0AB768C90340657C` @ `0x044FCEA0`, `u8,h,b,b,b->b`) -> `CPlayerSwitchMgr` `0x0284A940`
  - `PLAYER::_CHANGE_PLAYER_PERSCHAR_ASYNC` (`0xA0A1CFBB9A79C349` @ `0x044FCE20`, `u32,b,b,b,u64,i32->u64`) -> `0x0284AA10` (Jason <-> Lucia persistent character swap)

### 7.2 32 Removed `VEHICLE::` Customization Natives -> Shop-Item `CVehicleModComponent`

All `1,042` handlers in the `VEHICLE` translation unit (`0x04A7E000..0x04A98000`) are named (`0` unnamed), proving that **32 classic GTA V integer-index customization natives** (`SET_VEHICLE_COLOURS`, `SET_VEHICLE_CUSTOM_PRIMARY_COLOUR`, `SET_VEHICLE_CUSTOM_SECONDARY_COLOUR`, `SET_VEHICLE_MOD`, `TOGGLE_VEHICLE_MOD`, `SET_VEHICLE_WHEEL_TYPE`, `SET_VEHICLE_WINDOW_TINT`, `SET_VEHICLE_NEON_ENABLED`, `SET_VEHICLE_NEON_COLOUR`, `SET_VEHICLE_XENON_LIGHT_COLOR_INDEX`, `SET_VEHICLE_NUMBER_PLATE_TEXT`, `SET_VEHICLE_LIVERY`, `SET_VEHICLE_EXTRA`, `SET_VEHICLE_DEFORMATION_FIXED`, etc.) are **genuinely removed** in `1.0.2.1`.

Instead, vehicle customization uses 32-bit shop-item hashes applied to **`CVehicleModComponent`** (`CVehicleECS_C1E` @ `0x04E68150` / `GlobalECS_G40` @ `0x04E681D0`):
- `VEHICLE::SET_VEHICLE_MOD_KIT` (`0x3A33F4F946FA55EE` @ `0x04A93DF0`)
- `VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE` (`0xF8D9720AB9633C40` @ `0x04A7E390` -> `ApplyVehicleModItem` `0x03D1E490`)
- `VEHICLE::_REMOVE_MOD_ITEM_FROM_VEHICLE` (`0xBAF45734DD937C4E` @ `0x04A8CF40`)
- `VEHICLE::_GET_MOD_KIT_ITEMS` (`0x16622DEA083F0D14` @ `0x04A84550`, reads fitted kit hash at `[modComp + 0x2E0]`)
- `VEHICLE::_GET_PURCHASABLE_PAINT_RGB` (`0xCC9674C536710C5C` @ `0x04A858D0`)
- Direct part queries via `0x01244DC0(uint32_t* out_part, uint32_t ecs_handle, uint32_t category_hash)` after verifying `0x04E681D0(ecs_handle) != NULL`
- Nitrous boost directly via **`CVehiclePowertrainComponent`** (`CVehicleECS_C12` @ `0x050572A0`): `VEHICLE::_OVERRIDE_NITROUS_CAPACITY` (`+0xA8`), `VEHICLE::_SET_NITROUS_LEVEL` (`+0xA4`), `VEHICLE::IS_NITROUS_ACTIVE` (`+0xAC`)

### 7.3 Legacy Ped Spawning, Audio Leftovers & Visibility Neighbor Bit

- **No `PED::CREATE_PED`:** Replaced by `PED::_CREATE_PED_OUTFIT` (`0xC3A8018F37C83A00` @ `0x04BC8DC0`, 13 cells, `u64` MM3-64 model hash with `MI_TYPE_PED == 6`, packed `Vector3`, **radians** heading, ignored `+0x30` slot, 12-byte outfit struct, returning an 8-byte `u64` async handle).
- **Do NOT spawn `player_zero..player_three`:** Those strings at `.rdata:0x0615EE00..0x0615EE18` belong strictly to legacy `audSpeech` init checks (`0x025A55C0` / `0x00AD6C00`). Confirmed GTA VI protagonists are `player_jason` (`0xC0000003` / JOAAT `0x072B3FF4` / MM3-64 `0xB7431D4F0C0A634F`) and `player_lucia` (`0xC0000002` / JOAAT `0xD058819F` / MM3-64 `0xA6B910D64A400959`).
- **Safe Entity Visibility (`CVisibilityComponent` `GlobalECS_G1D` @ `0x04FF0CE0`):** When toggling visibility via the 3-arg visibility native, read `*(uint8_t*)(vis_comp + 0x28)` and pass `preserve_neighbor = ((vis_state & 0x02) == 0)` so neighboring visibility state bits are never clobbered (`plugins/vise-menu/src/scarlett_runtime.cpp`).

### 7.4 GTA V -> GTA VI `1.0.2.1` Modder Migration Cheat Sheet

| Area | GTA V Legacy Pattern | GTA VI `1.0.2.1` Scarlett Reality |
| :--- | :--- | :--- |
| Entity Handles | 32-bit `int` (1 stack cell) | **16-byte `scrGuid`** (2 stack cells, `vmovups`) |
| `Vector3` Args/Returns | 3 stack cells (`24 B` padded) | **Packed 16-byte `Vector3`** (2 stack cells; `alignas(16)` for `vmovaps` out-ptrs) |
| Native Return Buffer | `24 B` / 3 qwords | **`alignas(32)` `128 B` (16 qwords)** for AVX2 80-byte struct returns |
| Heading & Cam Rotation | Degrees (`0..360` / `-180..+180`) | **Radians** (`[0, 2π)` / `[-π, +π]`) |
| Model Hashes | 32-bit `JOAAT32` | **64-bit `MurmurHash3_x64_128` low64** (`0x04F66DE0`) |
| Law / Wanted Natives | `i32 playerIndex` | **16-byte `Ped` `scrGuid`** (`CLEAR_PLAYER_WANTED_LEVEL`, `SET_PLAYER_WANTED_LEVEL`) |
| Player Model Swap | `PLAYER::SET_PLAYER_MODEL` | **Dead queue (`0x06D31698`)** -> use `CHANGE_PLAYER_PED` / `_CHANGE_PLAYER_PERSCHAR_ASYNC` |
| Vehicle Customization | 32 integer-index setters (`SET_VEHICLE_MOD`, RGB) | **Removed** -> 32-bit shop-item hashes on `CVehicleModComponent` (`CVehicleECS_C1E`) |
| Wallet Cash & Weapons | `STAT_SET_INT` / `GIVE_WEAPON_TO_PED` | **`CPedECS_C26` `CInventory*`** -> cash item `0x96F2DE61` (`+0x18`) & weapon tx queue `0x02EE4C60` |
| Entity Property Access | Monolithic `CEntity`/`CPed`/`CVehicle` offsets | **ECS pools via `entity+0x9C`** (`CVehicleECS` `0x40000`, `CPedECS` `0x60000`, `CObjectECS` `0x80000`, `g_EcsDomainRegistry` `0x0ABBF3B0`) |

---

## 8. Additional Live Runtime Offsets (Equipped Weapon, Seats, Camera & UI State)

Community-verified `1.0.2.1` (COFF timestamp `0x6AF783D4`) offsets used by live runners and plugins without per-frame native calls:

### 8.1 Equipped Weapon, Current Vehicle & Seat References (#85)

- **Equipped Weapon in Hand:** `CPedECS_C4B + 0x1714` (`u32`) holds the equipped weapon hash (`WEAPON_UNARMED = 0xA2719263` when hands are empty).
- **Ped's Current Vehicle:**
  - **Primary path:** `CPedECS_C47 + 0x898` (`CVehicle*`) while bit `0x20` of `CPedECS_C47 + 0x10` is set.
  - **Fallback path:** bit `0` of `CPedECS_C46 + 0xDB2`, with the vehicle pointer at `CPedECS_C46 + 0xDA0`.
- **Vehicle Seat References:**
  - Look up slot `+0x77` for the vehicle's entity type in `g_EcsDomainRegistry` (`0x0ABBF3B0`, stride `0x238`).
  - Seat manager at seat component `+0x40`: byte `+0x00` is the driver seat index (`0..15`); `+0x44` holds 16 `u32` ped pool references (one per seat).
  - Reference validity check against the pool slot flag: `(slot_flag & 0x07FE0000) == (ref & 0xFFFE0000)` against the main ped pool (`0x0ABB6918`) or fallback ped entity pool (`0x0ABBE7D8`).
- **Vehicle Model Class (`CVehicleModelInfo + 0x1DC`, `u32`):** `0` = car, `1` = plane, `5` = helicopter, `6` = blimp (`9..11` with `([+0x408] >> 7)` = jetski); aircraft bitmask check: `(0x62 >> type) & 1`.

### 8.2 Vehicle Camera Auto-Centre & On-Foot Look Input (#84)

- **Vehicle Camera Auto-Centre (`RVA 0x00B69900`):**
  - Signature: `void auto_centre_update(void* ac, uint8_t flag)` (`rcx`, `dl`; single call site at `0x007C5EE1`, `flag == 0` while in a vehicle).
  - Object layout: `+0xD8` followed heading ptr, `+0xE0` pitch ptr, `+0xE8` output ptr, `+0xF0` four output floats, `+0x48` / `+0x64` / `+0x80` / `+0x9C` four `0x1C`-byte damped springs (velocity `+0x04`, value `+0x10`, scale `+0x18`), and `+0x178` reset float.
- **On-Foot Look Input (`look_pull`, `RVA 0x00E4E3D0`):**
  - Prologue: `41 57 41 56 56 57 55 53`. Fills the shared look input block read by both on-foot cameras: `+0x00` heading (radians), `+0x04` pitch (radians), `+0x30` / `+0x34` camera zoom scale.

### 8.3 Pause/Menu Flags, HUD Screen Table, Map Handler & `EXIT_GAME` (#82)

- **Out-of-Play Flags (non-zero means out of gameplay):**
  - `0x09848C01` (`u8`): front end active
  - `0x0ABBE2E0` (`u8`): user pause
  - `0x0ABBE2E1` (`u8`): menu pause
  - `0x07446278` (`u8`): system pause
  - `0x07453ED0` (`u32`): extra pause
  - `[0x09E24DF8] + 0x14` (`u32`): modal/alert screen showing
- **HUD Screen Table (`0x0999ABD8`):** Manager `+0x20` points to a JOAAT-sorted array of 16-byte entries (`u32 hash`, `+0x08` component ptr), count `u16` at `+0x28`. Visibility (matching `0x052295A0`): vtable slot `+0x28 == base + 0x04DF8430`, `u8 [+0x3A] == 2`, `u16 [+0x38] == 0`, and `u32 vis = [+0x34]` satisfies `(vis & 2) || !(vis & 1)`. Known hashes: `PauseMenu = 0x01C46AD2`, `ShopMenu = 0x4CE02008`, `QuickSelect = 0x2C790E9C`.
- **Map Input Handler:** Vtable `0x061BAE50` (map manager `0x074FC260`): update `0x02322EA0` (`41 57 41 56 41 55 41 54`), bind `0x02323DF0`, unbind `0x02322A20`, destructor `0x02322DC0`; helpers: target delta `0x022DAAC0`, pivot zoom `0x022DAF20`, screen-to-world `0x022DA8C0`, set cursor `0x023246D0`.
- **Pause Menu `EXIT_GAME`:** `StateDispatchScriptEvent` enter vtable slot 8 (`0x062F1010` -> `0x027DD320`, prologue `56 57 48 83 EC 38 48 8D 7C 24 20`) dispatches the state hash at `state + 0x20` (`EXIT_GAME = 0xF352993A`).
