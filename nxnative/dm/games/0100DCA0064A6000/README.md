<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Luigi's Mansion 3

![Luigi's Mansion 3](../../../../docs/images/luigis-mansion-3.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `0100DCA0064A6000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v327680 Xiaomi 17 (Adreno 840, Android 17) |
| App package | `org.nx2a.luigismansion3` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `docked=0` | pause menu default on first launch: docked mode (1) or handheld mode (0) |
| `DM_NVN_CPU_NO_ACCESS_IMAGE_FIRST_USE=1` | 1 = upload initial data for uncompressed 2D colour IMAGE textures in CPU_NO_ACCESS storage once, unless a GPU-written image overlaps them |
| `DM_VK_ZEROCOPY_LAZY=2` | which zero-copy pools get their buffer only when the GPU first uses them (vk_pool_of, pool_back: a slab's slot or a kept buffer as at creation; until then the … |
| `DM_VK_ZC_CHUNK_MB=32` | the chunk size in MB that a memory pool over it is cut into (unset: 256 MB, or the largest of 128 / 64 / 32 MB that this gralloc takes when it refuses 256 MB, … |
| `DM_VK_SUBGROUP_LACK=0x30` | this fork's: subgroup classes (`VkSubgroupFeatureFlagBits`: shuffle 0x10, shuffle relative 0x20) a fragment shader is taken not to have, though the device … |
| `DM_VK_PCACHE_BG_ONLY=1` | save the Vulkan pipeline cache when the app goes to the background, and while the game plays only every 5 minutes with memory to spare (memory pressure 0): no … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.4.0 (`v327680`). Put the base game and update dumps in one folder as separate files.

## Frame rate

- SurfaceFlinger recorded 908 actual presents over 30.231 seconds in the stationary lobby on Xiaomi 17, averaging **30.0 fps**. The median and 95th percentile present intervals were both 33.24 ms.
- The game profile targets 60 fps. The default Android adaptive governor settled at 30 fps in this scene.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Xiaomi 17 (Android 17) | Adreno 840 | system | 1.4.0 (`v327680`) | Debug build `b3ed186` | Reached the title, menus, opening and playable hotel lobby |

## Options

To follow the Android system language at startup, select **Follow Android system language** in the GUI's **Game language** field or pass `--language system` when porting.

```text
python -m porter port "<game folder>" --version v327680 --language system
```

## Quirks and known issues

- Android support is experimental. Later areas and long-session stability still need testing.

## Lobby rendering

The lobby binds prefilled 2048 × 2048 `RGB9E5` and `R8_UNORM` material atlases as `IMAGE` textures in a `CPU_NO_ACCESS` pool. Missing first uploads made the carpet, floor tiles, and stairs dark. The profile enables `DM_NVN_CPU_NO_ACCESS_IMAGE_FIRST_USE=1` to seed these images once. The Vulkan backend skips the upload when overlapping storage has been written by the GPU.

## Validation

Both Vulkan atlas readbacks matched the deswizzled guest storage byte for byte. A registered-profile build produced the APK and data pack from separate base and update dumps.

- The November 20, 2026 lobby frame is a 1920×1080 game render resized to 1280×720. The carpet, floor tiles, and stairs render normally, and the game render has no Android gamepad overlay.
- With `--language system`, the phone's system locale selected `zh-Hans`. A temporary English (UK) locale for the test app selected `en-GB`. Clearing that app override restored `zh-Hans` on the next launch.

```text
[locale] Android zh-CN -> game zh-Hans
[locale] Android en-GB -> game en-GB
```
