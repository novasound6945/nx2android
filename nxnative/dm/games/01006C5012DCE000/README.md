<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# ROMANCE OF THE THREE KINGDOMS XIV

![ROMANCE OF THE THREE KINGDOMS XIV](../../../../docs/images/romance-of-the-three-kingdoms-xiv.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01006C5012DCE000` |
| Tested with nx2android | `v0.4.0` |
| Tested build and device | - |
| App package | `org.nx2a.t01006c5012dce000` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_GPL_ANNOUNCE=0` | 0 = a big bundle's shader parts are made only when a draw needs them, not when the game sets a program's shaders (fewer parts and less SPIR-V kept for an … |
| `DM_VK_ZEROCOPY_LAZY=2` | which zero-copy pools get their buffer only when the GPU first uses them (vk_pool_of, pool_back: a slab's slot or a kept buffer as at creation; until then the … |
| `DM_VK_ZC_CHUNK_MB=128` | the chunk size in MB that a memory pool over it is cut into (unset: 256 MB, or the largest of 128 / 64 / 32 MB that this gralloc takes when it refuses 256 MB, … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.1.1.
- The profile was checked with `v786432` (the `tested` row of android.tsv).

## Frame rate

- 30 fps (as on Switch).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Xiaomi 2410DPN6CC haotian (Snapdragon 8 Elite, Adreno 830, Android 16) | Adreno 830 | not recorded | 1.1.1 (v786432) | `v0.4.0` | playable |

Tested on the Xiaomi 2410DPN6CC (Adreno 830).

## Options

- Not recorded.

## Quirks and known issues

- Not recorded.

## Porting notes

Update v786432 (1.1.1) over the base game, with add-on content 49 (the expansion pack itself). Koei Tecmo's KTGL on NVN, SDK 10.4.1. Modules `main`, `subsdk0` (NintendoSDK_movie: the MP4 opening and event movies) and `sdk`. Plays on Android at 30 fps, as on the Switch.

### What it needs

| Setting | Where | Why |
|---|---|---|
| the DSP service's work-buffer budget, with the local CPU/manual buffer supplied by the host | `dm/host/hle_audren.c` (`ar_service_work_size`, `ar_open`) | KTGL's internal pools have a few hundred bytes to spare; the CPU-sized allocation (1.37 MB more) pushed one over and the subsystem's process step returned -51; see [Audio](#audio) |
| `nn::fs::QueryMountRomCacheSize(size_t*, int)` and `nn::fs::MountRom(const char*, int, void*, size_t)` | `dm/host/hle_fs.c` | the game calls the option-word forms at `main+0x5a20` / `main+0x5a80`; without them it aborts at `[RED] sf: the game connects to service fsp-srv itself` |
| the resource pump sleeps 262 µs before each pass, and its zlib stream's polls 50 µs each, instead of yielding (1.0.10 main) | `patches.py` | see [Resource pump](#resource-pump) |

Code cuts for 1.0.10's main only (below). The frame rate needs none: the game is 30 fps on the Switch too.

### Resource pump

KTGL's resource scheduler thread (`KIDSResourceScheduler`, priority 44, core 0) wakes on a light event and then runs a pump (`main+0x3387f0`) that loops while its flag word says a resource was requested or released (bits 27 / 28 of `S+0x1c8`, set from about 330 places on a refcount's 0↔1 step, with no signal). Each pass yields and walks the whole resource table for loads and frees to hand out. While the game keeps taking and dropping resources (title → campaign map) the pump never leaves its loop. On the Switch the yield hands core 0 to the main thread (also priority 44 on core 0), so the pump runs only in that core's idle time. On Android it took a core of its own: `[RED] yield watchdog: thread 0x1005 'KIDSResourceScheduler' ... yielded 36713 times a second for 30 s` (Retroid Pocket 6, 1.0.10), and the host's yield back-off did not catch it, because each pass that hands something out moves the registers it watches. The cut in `patches.py` makes every pass sleep 262 µs (`nn::os::SleepThread`) instead of yielding. A first version kept the yield of the first pass after each wake-up: the watchdog then still counted 38,775 yields a second (Retroid Pocket 6, 1.0.10-7), because the waiters' readiness checks wake the pump tens of thousands of times a second while it sleeps; sleeping on that pass too keeps bit 26 set meanwhile, so they stop waking it. Every pass still handles everything pending, so a request waits at most one such sleep.

The pump's loads read compressed resources through KTGL's zlib stream, which inflates ahead in one `zlib_worker` thread per 16 KB buffer (`main+0xd630`). A worker that finishes a chunk sets the buffer's state word and goes back to its own event without signalling anyone, so a reader that needs a buffer still being inflated polls it: `nn::os::SignalEvent` on the worker's event, then `nn::os::YieldThread`, inlined nine times (the stream's read, skip, detach and close). With both pump cuts the watchdog still counted 39,868 yields a second in `KIDSResourceScheduler`, in that read (`bt main+0x14b34 main+0x176a0 … main+0x338af4`: a G1T texture's header read at `main+0x14b00`). The back-off missed this one too, for another reason: the poll keeps its registers, but every wait is a run of its own (between two waits the reader moves on to another buffer, and its refill wakes a worker with an SVC) and lasts about one chunk's inflate, under the back-off's 2 ms grace, so every poll was a plain `sched_yield`. The nine yields now call a stub (`main+0xecd4`) that sleeps 50 µs (`nn::os::SleepThread`; the host sleeps from 20 µs on, so these are no longer yields). A buffer that is ready is still taken at once; one still being inflated is taken at most one sleep after its inflate ends (about 100 µs with Android's 50 µs timer slack), once per 16 KB chunk at worst. 1.1.1's main (`33e595cf…`) is a different build and has no cut: its bytes were not checked.

### Audio

`OpenAudioRenderer` is taken over (CPU rendering + manual execution, then the host's render thread), and the game sizes its own allocation by `GetAudioRendererWorkBufferSize`. Answering with the local SDK's CPU + manual size (0x60e000) rather than the DSP service's requirement (0x4c4000) made the game reserve 1.37 MB more than on hardware. Its internal pools are laid out to within a few hundred bytes, so a later allocation failed, the subsystem's process step returned -51, audio was torn down and the boot exited cleanly (`nnMain returned 0`) with no error line. The service's own formula now answers and the CPU representation is host storage taken at open and freed at close.

The same game's Eden report ([Issue-Reports#387](https://github.com/eden-emulator/Issue-Reports/issues/387)) found the same failure on an emulator and fixed it by rebalancing the pools themselves — same 0x7248-byte request refused with 0x6CD0 left.

### Memory

The defaults hold. The game makes no `nn::os::AllocateAddressRegion` region in anything tested here: no `[mem] ... address regions live` line appears,
and the campaign runs the same with `mem_alias` at 4.375 GB and at the profile's 256 MB. The SDK's node area is cut from 1 GB to 62 MB by
`dm/tools/sdk_patches.py` for this sdk build (`d9add76fc264`), which is where that cut belongs; the profile does not carry it.

The first turn of a campaign takes a while — a few seconds of the screen sitting still before the map comes up. It is the engine loading the scenario,
not a freeze: the frame count keeps rising and the sound keeps playing, and the turn itself then runs at the same rate as the rest of the map.

### Files and shaders

- RomFS: 12 GB, 1,019 files in the data pack. `0002/` holds the engine's `.rdb` archives and their `.bin` volumes, `0001_SC` / `0001_TC` the message data, `0004/` the maps; add-on content 49 is the expansion's own volume.
- `shader_split.py` finds 55,383 shaders; the Vulkan bundle carries 55,391 (the split's supplemental vertex/pixel pairs included). All translate. GLSLC outputs in `main` and the G2S containers in `0002/` are the two sources, as in the other KTGL games.
- The game reads its archives by offset, so the `.bin` extensions stay uncompressed (`zip_store`).

### Frame rate (porting notes)

30 fps, as on the Switch: frame time p50 33.3 ms, GPU 20.7 ms and replay 2.6 ms a frame on the campaign map, no frame dropped on screen.

60 fps was investigated and is out of reach on this GPU. The four places the engine's cap lives are known and each can be moved:

| What | Where | How |
|---|---|---|
| the frame-rate table | `main+0x1e47120`, entries 30 and 60 | 68 reads pick an entry through the u32 at `main+0x27c16e0` (`ldr s0,[x9,x8,lsl #2]`), zero at boot and never written |
| the lock's own copy | `main+0x896c70`: `ldr w8,[x22,#0x30]` → `[x23+0xc0]` | reads a runtime field that holds 30 whatever the table says |
| the clock step | `main+0x1e3a484`, the float `main+0x11a0020` adds | 1/30 at boot; must move with the table or the game runs at half speed |
| the present interval | `main+0xa677f4` sets 2 | the host can hold it at 1 |

FPSLocker's config for this build (`33E595CFF4FCB981.yaml`) moves the first three; the fourth is the host's `present_interval display`. With all four applied the lock is lifted (the game asks for 60 and the host presents one frame a tick) and the frame still takes 33.3 ms: the GPU needs 20.7 ms for the map against 7 ms on the Mac host for the same scene, so the ceiling on an Adreno 830 is about 48 fps. `DM_RENDER_SCALE=0.75` and handheld mode (`DM_OPMODE=0`) bring the GPU time to 4–14 ms but the frame stays at 33 ms, so the engine's own step — not the GPU — sets the pace once the lock moves; that is where a 60 fps attempt has to continue.

### Testing

Xiaomi 2410DPN6CC (haotian, Snapdragon 8 Elite, Adreno 830, Android 16), wireless adb, `porter port --experimental --touch`:

- the logos, the title screen, the settings screen (every row drawn and switchable), a new game from the faction select through the opening narration into the campaign map, a city panel opened on the map, the officer list, and a save the game commits (#7) without an error;
- 30 fps with frame time p50 33.3 ms, p95 35 ms, 0 frames dropped on screen; audio 0 underruns over 48,000 frames with 5 catch-up renders;
- a re-run after a restart continues from the save.

### Open

- **Touch on list screens.** Touch reaches the game correctly (Start/End balanced, coordinates across the 1280×720 panel, gestures recognized). The officer list still behaves as on hardware: a tap selects the officer and the game moves focus into the detail pane, and list paging is a right-stick operation. The Switch's own touch cannot do the scrollbar or some list operations either (KOEI's FAQ). A two-finger swipe as synthetic buttons, as NX2Apple's `DM_SWIPE_BTNS` does for the same game, is the planned fix; it is not implemented here.
- **60 fps**: see above; the engine's step after the lock moves is the next thing to find.
