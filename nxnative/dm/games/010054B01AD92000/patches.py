# Unicorn Overlord, Asian release (010054B01AD92000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a
# module's NSO build ID; CUTS as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # Unicorn Overlord (Asia) 1.05 (v262144) main: the render fiber's wait for the GPU. The renderer (global R at main+0x3a8c930) creates two fiber threads at main+0x5e4948, both
  # priority 44 on core 1 (mask 0x2, main+0x5e8ed0): 'FnSwitchRenderFiber' (R+0x3028, constructor main+0x5e4bfc, Run main+0x5e4ca0 = vtable slot 2, called by the thread entry
  # main+0x5e8ea4) and 'FnSwitchGpuWaitFiber' (R+0x3030, constructor main+0x5e54b0, Run main+0x5e7b44 → main+0x5e5540). Each has a manual-clear nn::os event at +0x1f8 (main+0x5e4bec)
  # that means "busy": whoever hands it work signals it, and the fiber clears it when the work is done. Per frame the RenderFiber builds the frame, then waits until the GpuWaitFiber
  # is done with the previous one: while (nn::os::TryWaitEvent(GpuWaitFiber+0x1f8)) SleepUs(10) (main+0x5e4fa4–0x5e4fc4; SleepUs main+0x5af178 is nn::os::SleepThread(w0 × 1000 ns),
  # PLT main+0x84ca60), keeps the time it waited (+0x238), then nvnCommandBufferEndRecording, nvnQueueSubmitCommands, nvnQueueFenceSync (frame slot +0x58f8), nvnQueueFlush, hands the
  # frame to the GpuWaitFiber (+0x220 / +0x224) with SignalEvent, and waits on its own event for the next frame. The GpuWaitFiber does nvnQueuePresentTexture, nvnSyncWait(slot +0x5938,
  # forever) and nvnSyncWait(slot +0x58f8, the frame's fence, forever), copies two values of the frame slot to R+0x48620 / R+0x48628, then ClearEvent(own) and WaitEvent(own). So the
  # RenderFiber's poll waits for the GPU to finish the previous frame and its present (one frame in flight). On the Switch the 10 µs is a real sleep, in which core 1 goes to the
  # GpuWaitFiber or idles. On the host it is below 20 µs, which svc 0x0B (hle_thread.c) treats as a yield: each poll was a sched_yield. On a Retroid Pocket Duo on the battle result
  # screen: "[RED] yield watchdog: thread 0x1002 'FnSwitchRenderFiber' ... has yielded 74704 times a second for 30 s" (bt main+0x5e8ec0: the frame of Run itself, so the frameless
  # SleepUs → SleepThread call at main+0x5e4fb4). The host's back-off sees each wait as one run (the poll keeps x19–x28, and TryWaitEvent of an uncontended event makes no SVC), but it
  # lets a run's first 2 ms through as plain sched_yield, and this wait comes once every frame.
  # The poll's argument is now 50 (mov w0,w24 → mov w0,#50; w24 = 10 is set at main+0x5e4d10 and used only here): SleepUs(50) = nn::os::SleepThread(50,000 ns), a sleep on the host
  # (20 µs and more). The TryWaitEvent check before the first sleep stays, so a GpuWaitFiber that is already done is taken at once; otherwise the submit comes at most one sleep
  # (50 µs, with Android's 50 µs timer slack about 100 µs) after the GpuWaitFiber clears its event, once a frame.
  # Not cut: the same SleepUs(10) polls elsewhere in the renderer (main+0x5e51a0 in main+0x5e5160, which waits for R+0x485f8, cleared by the GpuWaitFiber when its present returns, and
  # main+0x5e74a4 / 0x5e75e4 / 0x5e7618 / 0x5e78a4 / 0x5e78d4, SleepUs(1) at main+0x5e7924 / 0x5e7944) were not in the watchdog's backtrace. The main thread's wait for the RenderFiber
  # (main+0x5e92c0, the dump's bt main+0x5a05d0) polls TryWaitEvent(RenderFiber+0x1f8) with SleepUs(100) and its frame limiter sleeps the rest of the frame once: sleeps on the host
  '9c3116f0333ea157526612d17354b375': [
    (0x5e4fb0, 'e003182a', '40068052', 'render fiber wait for the GPU wait fiber (main+0x5e4fa4–0x5e4fc4): mov w0,w24 (10) → mov w0,#50; SleepUs (main+0x5af178) → nn::os::SleepThread(50 µs) instead of 10 µs, which the host yields'),
  ],
}
