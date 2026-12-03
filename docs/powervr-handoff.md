# PowerVR (Pixel 10 Pro XL) Investigation & Handoff Notes

**Device:** Google Pixel 10 Pro XL (`58181FDCQ0035M`), Google Tensor G5  
**GPU / Driver:** PowerVR D-Series DXT-48-1536 MC1, PowerVR D-Series Vulkan Driver `26.1@6967606` (`driver_id = 7`, `VK_DRIVER_ID_IMAGINATION_PROPRIETARY`)  
**Test App:** `01001F5010DFA000` (Pokémon Legends: Arceus)

---

## 1. Branch & PR Status

- **`pr/powervr-bcn-defaults`** (pushed to `Pathansan/peanuts-native`, clean & ready for upstream PR):
  - Based on `origin/main` `663e598b` (Peanuts Native `0.1.11`).
  - Commit `19b62ae2`: `peanuts: add software BC1-BC7 fallback with BC7->ASTC4x4 transcoding` (`pn_bcdec.cpp`, `peanuts_bcdec.h`, `vka.h`, `vka_tex.c`).
  - Commit `cb0d2151`: `vk_android: add PowerVR defaults (CS_WARM, PUSH_DELTA, CLASSIC_RP)` (`vka_auto.h`, `vka_dev.c`, `vka_draw.c`, `vka_pso.c`, `docs/advanced_settings.tsv`, `dm/tools/tests/test_auto_defaults.py`, `android/README.md`).
  - Verified: `python -m unittest dm/tools/tests/test_auto_defaults.py` (3/3 passed) and `python dm/tools/docs_symptoms.py` (0 errors, 1111 symptoms).
- **`main`** (working/diagnostic branch on `Pathansan/peanuts-native`):
  - Contains `.github/workflows/build-apk.yml` (publishes APK to `dev-latest` GitHub release).
  - Contains diagnostic env vars (not on `pr/powervr-bcn-defaults`): `PN_PVRC_SW_BC`, `PN_PVRC_LOG_DIAG`, `PN_PVRC_ID_SWIZZLE`, `PN_PVRC_ZERO_69`, `PN_PVRC_DUMP_FS`, `PN_PVRC_ZERO_ATT`, and `DM_VK_GPUPROF` `NK=16`.

---

## 2. Verified Fixes & Performance Measurements

- **Software BC1–BC7 + 4-thread `BC7 -> ASTC 4x4` (`pn_bcdec.cpp`):**
  - PowerVR reports `textureCompressionBC = 0` and `textureCompressionASTC_LDR = 1`.
  - BC1–BC5 decode to `RGBA8`, BC6H to `RGBA16F`, BC7 transcodes on 4 threads to `ASTC 4x4` (with `RGBA8` fallback if ASTC is unavailable).
  - Visuals match `RGBA8` identically, with 4× lower BC7 memory/bandwidth and zero 1.5s upload stalls.
- **`DM_VK_CS_WARM=1` (`vka_auto.h`):** Enabled automatically for `driver_id=7`.
- **`DM_VK_PUSH_DELTA=1` (`vka_auto.h`):** Verified `partial pushes (DM_VK_PUSH_DELTA) wrote 41 % of their descriptors` (59% fewer descriptor writes).
- **`DM_VK_CLASSIC_RP=1` (`vka_auto.h`):** Improved FPS from `19.1–19.9 fps` (`GPU busy p50 37.0–40.5 ms`) to `20.1–21.4 fps` (`GPU busy p50 34.9–37.2 ms`).

---

## 3. Open Issue #1: Cyan Hut / Cart / Rocks / Tree Trunks

### Symptom
The hut, cart, rocks, and tree trunks render **teal/cyan** (looks like the red channel is missing/zeroed), while barrels right next to the hut, ground, hills, grass, tree leaves, characters, and UI render with normal colors.

### Narrowed-Down Shaders (`DM_VK_SKIP_FS`)
All 5 offending fragment shaders run in the main G-buffer pass (`step #68` / `#70`: `1920x1080x1 c1:43C c2:37C c3:37C c4:122C d:129`, where `43=RGBA8_SRGB`, `37=RGBA8_UNORM`, `122=B10G11R11_UFLOAT_PACK32`):
- **Hut / cart / rocks:** `b7a1b218f3566864` (VS `bcf5665ca72cf59c`), `6ecb594e764100a2` (VS `bcf5665ca72cf59c`)
- **Tree trunks:** `25e8e57a8bfdfbee` (VS `3f05dbef9c0f8dd7`, `3beb358702ba8975`), `acb7e105025372eb` (VS `3beb358702ba8975`), `f57fa70a7190df7b` (VS `dd482753b8a5e6b5`)

### Already Ruled Out
- BC7 -> ASTC 4×4 (`PN_PVRC_SW_BC=0` forcing `RGBA8` still has cyan).
- `VkComponentMapping` swizzle (`PN_PVRC_ID_SWIZZLE=1` forcing identity still has cyan).
- Vertex format `0x69` `A2B10G10R10_SNORM_PACK32` (`PN_PVRC_ZERO_69=1` still has cyan).
- Dynamic vertex input state (`DM_VK_VIN_DYN=0` still has cyan).
- `DM_VK_UBWC=0`, `DM_VK_SUBGROUP_PIN=0`, `DM_VK_ONE_LANE=1`, `DM_VK_CLASSIC_RP=0`/`1`, `DM_VK_PUSH_DELTA=0`/`1`, `DM_VK_CS_WARM=0`/`1`, `DM_VK_BAR_*` — all still have cyan.
- SPIR-V inspection: `b7a1b218f3566864` and `25e8e57a8bfdfbee` have structurally identical `loc 1`–`loc 4` outputs to normal-rendering `4940f9f3f630090d`.

### Next Step to Isolate (`PN_PVRC_ZERO_ATT` on `main`)
Commit `5764c690` added `PN_PVRC_ZERO_ATT` in `dm/gfx/vk_android/vka_pso.c` (`pstate_fill`): when set to an attachment index (`4`, `3`, `2`, `1`), it sets `P->cb[att].colorWriteMask = 0` for the 5 cyan fragment shaders.
1. Pull the CI-built APK from `dev-latest` (or Actions) and install via `adb install -r`.
2. Push `/sdcard/Android/data/dev.nxnative.android/files/env.txt` with `PN_PVRC_ZERO_ATT=4` (`loc 4` = `B10G11R11_UFLOAT_PACK32`):
   - If cyan disappears → bug is in `loc 4` (`B10G11R11_UFLOAT_PACK32` or UBO feeding it).
   - Otherwise test `PN_PVRC_ZERO_ATT=2` (normal), `3` (material), `1` (albedo) to isolate the exact attachment, then dump/inspect the bound textures or UBOs for that attachment.

---

## 4. Open Issue #2: GPU Frame Time Bottleneck (`DM_VK_GPUPROF`)

From `DM_VK_GPUPROF` (`64.27 ms` total GPU time on village/beach scene):
- `44×` `64x64x1 c0:76..c5:76` passes take **`25.19 ms`** (~39% of GPU time).
- `vka_tf.c` (transform feedback / skinning?) takes **`6.57 ms`**.
- Together those two account for **`31.76 ms`** out of `64.27 ms` total GPU time. Investigating why those `64x64` passes are so expensive on PowerVR is the main FPS win after fixing the cyan bug.
