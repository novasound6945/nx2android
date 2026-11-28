# Romance of the Three Kingdoms XIV with Power Up Kit (01006C5012DCE000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies
# those of a module's NSO build ID; CUTS as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # Romance of the Three Kingdoms XIV with Power Up Kit 1.0.10 (v786432) main: KTGL's resource pump. The thread 'KIDSResourceScheduler' (entry main+0x38e340 → main+0x338670, priority 44
  # core 0) waits on a light event (S+0x1d8), then runs the pump main+0x3387f0(this, NULL). The pump loops while the scheduler's flag word (S+0x1c8) asks for a pass: bit 28 = a resource was
  # released (main+0x33cfa0), bit 27 = one was requested (main+0x33ceb0; both called on a refcount's 0↔1 step, from about 330 places). Each pass yields (main+0x338898, nn::os::YieldThread),
  # clears the bit and walks the whole resource table (S+0x170: per 32 resources a wanted / resident / in-progress word) for resources to load (main+0x339170) or free (main+0x338fc0); the
  # load walk starts over (bit 27 set again) when a release or a failed load comes in meanwhile. Request and release set the bits but signal nothing, so while the game keeps taking and
  # dropping resources (title → campaign map) the pump never leaves its loop: on Android it yielded 36,713 times a second for 30 s and more ("[RED] yield watchdog ... 'KIDSResourceScheduler'").
  # On the Switch that costs nothing: the main thread has the same priority on the same core (NPDM: 44, core 0) and Horizon does not time-slice equal priorities, so the yield hands it the
  # core and the pump only runs in the core's idle time. On the host the yield is a sched_yield on a core of its own: a full core. The host's yield back-off (hle_thread.c thr_yield) does not
  # catch it: a pass that finds nothing leaves x19–x28 as they were, but a pass that hands out a load or a release moves x22–x25 / x28 (the table entry and bit it handled) and may make
  # other SVCs, and either starts the run again before its 2 ms grace runs out.
  # The pump's loop edges (main+0x338ec4 / main+0x338ed4, b.ne → the loop head main+0x338890) now go through a stub in the padding after the pump (main+0x338fa4, then main+0x3387e4): with
  # no job context, nn::os::SleepThread(0x40000 ns, 262 µs; the pump itself sleeps 1 ms when a load cannot be handed out, main+0x338b94) instead of the yield, then the pass. The first pass
  # after the event still yields once and runs at once, and every pass still handles everything that is pending, so a request made during a session waits at most one such sleep
  # (the host's back-off also sleeps at most 250 µs in a wait that has lasted). A caller with a job context (main+0x33dfcc) never yielded and does not sleep
  # The loop head's own yield (main+0x338898, the first pass after each wake of the light event) sleeps too since 1.0.10-8: on a Retroid Pocket 6 with only the loop edges
  # cut the watchdog still counted 38,775 yields a second at the same site (bt main+0x338760), so the thread is woken tens of thousands of times a second (by the waiters'
  # readiness kicks, main+0x33bb10, which signal while bit 26 says it sleeps) and each wake yielded once. Sleeping there (bit 26 stays set meanwhile, so the waiters
  # stop signalling) caps the ping-pong at about 3,800 passes a second, each still handling everything pending
  'c00aa2ebf01d3a48500e641e03c7d884': [
    (0x338898, '1e3a5394', 'd3ffff17', 'resource pump loop head: bl nn::os::YieldThread (PLT main+0x1807110) → b main+0x3387e4 (sleep 262 µs, then the pass)'),
    (0x3387e4, '000000000000000000000000', '8000a052723b53942c000014', 'resource pump loop edge, part 2 (padding): mov w0,#0x40000; bl nn::os::SleepThread (PLT main+0x18075b0); b main+0x33889c (the pass)'),
    (0x338ec4, '61ceff54', '01070054', 'resource pump loop edge: b.ne main+0x338890 (the loop head\'s yield) → b.ne main+0x338fa4 (sleep, then the pass)'),
    (0x338ed4, 'e1cdff54', '81060054', 'resource pump loop edge: b.ne main+0x338890 (the loop head\'s yield) → b.ne main+0x338fa4 (sleep, then the pass)'),
    (0x338fa4, '000000000000000000000000', 'e82340f9a8c7ffb50efeff17', 'resource pump loop edge, part 1 (padding): ldr x8,[sp,#0x40] (job context); cbnz x8,main+0x33889c (with one: the pass, no sleep, as it had no yield); b main+0x3387e4'),
  ],
}
