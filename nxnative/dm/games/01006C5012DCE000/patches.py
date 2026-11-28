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
    # The pump's loads read compressed resources through KTGL's zlib stream (vtable main+0x238f6b8; the scheduler's S+0x80, made at main+0x32cb80, another at main+0xb923ac). main+0xdc70
    # opens it with 16 KB buffers and one 'zlib_worker' thread per buffer (main+0xd630: WaitEvent on the thread's own auto-clear event +0x1d0; state 10 → inflate → 20, 30 → 40 and exit);
    # main+0xe0e0 attaches it to a resource, reads the first chunks, sets their buffers' state words (+0x3c) to 10 and signals the workers. A worker that finishes writes 20 and goes back to
    # its event: it signals nobody. So whoever needs a buffer that is still being inflated polls, in a loop the compiler inlined nine times: while the buffer has a worker and its state is
    # 10 or 30, nn::os::SignalEvent(worker+0x1d0) and nn::os::YieldThread (read main+0xe970: 0xe9fc / 0xeb88; skip main+0xe360: 0xe3e4 / 0xe664 / 0xe6e8 / 0xe834; detach main+0xe270:
    # 0xe2f0; close main+0xdf20: 0xdf7c / 0xdfec). On a Retroid Pocket 6 with the pump cuts above the watchdog still counted 39,868 yields a second in KIDSResourceScheduler, in the read
    # (bt main+0x14b34 main+0x176a0 ... main+0x338af4: a G1T texture's header read, main+0x14b00, through the resource stream's read main+0x32fc80, a tail branch to main+0xe970). The
    # host's back-off did not catch it: the poll keeps x19–x28, but every wait is a run of its own (between two waits the reader moves on to another buffer, so x19–x28 change, and its
    # refill wakes a worker that went back to its event: SignalEvent of a cleared event, svc 0x1D) that lasts about one chunk's inflate, under the 2 ms grace, so each poll was a plain
    # sched_yield. On the Switch, as with the pump, the yield hands core 0 to the main thread. The nine yields now call a stub in the padding after the read (main+0xecd4): mov w0,#50000;
    # b nn::os::SleepThread (a tail branch: it returns to the poll), so each poll sleeps 50 µs on the host (20 µs and more is a sleep, hle_thread.c svc 0x0B, not a yield) instead. The
    # kick stays, and the state is checked before the first poll, so a buffer that is ready is taken at once; one still being inflated is taken at most one sleep (50 µs, with Android's
    # 50 µs timer slack about 100 µs) after its inflate ends, per 16 KB chunk
    (0xecd4, '0000000000000000', '006a985236e25f14', 'zlib stream poll stub (padding after the read main+0xe970): mov w0,#50000 (50 µs); b nn::os::SleepThread (PLT main+0x18075b0), which returns to the poll'),
    (0xdf7c, '65e45f94', '56030094', 'zlib stream close (main+0xdf20), wait for the inflate: bl nn::os::YieldThread (PLT main+0x1807110) → bl main+0xecd4 (sleep 50 µs)'),
    (0xdfec, '49e45f94', '3a030094', 'zlib stream close (main+0xdf20), wait for the worker to exit: bl nn::os::YieldThread → bl main+0xecd4 (sleep 50 µs)'),
    (0xe2f0, '88e35f94', '79020094', 'zlib stream detach (main+0xe270), wait for each buffer\'s inflate: bl nn::os::YieldThread → bl main+0xecd4 (sleep 50 µs)'),
    (0xe3e4, '4be35f94', '3c020094', 'zlib stream skip (main+0xe360), wait for the buffer it starts in: bl nn::os::YieldThread → bl main+0xecd4 (sleep 50 µs)'),
    (0xe664, 'abe25f94', '9c010094', 'zlib stream skip (main+0xe360), wait for a skipped buffer (the check again after taking it): bl nn::os::YieldThread → bl main+0xecd4 (sleep 50 µs)'),
    (0xe6e8, '8ae25f94', '7b010094', 'zlib stream skip (main+0xe360), wait for each skipped buffer: bl nn::os::YieldThread → bl main+0xecd4 (sleep 50 µs)'),
    (0xe834, '37e25f94', '28010094', 'zlib stream skip (main+0xe360), wait for the buffer it ends in: bl nn::os::YieldThread → bl main+0xecd4 (sleep 50 µs)'),
    (0xe9fc, 'c5e15f94', 'b6000094', 'zlib stream read (main+0xe970), wait for the current buffer: bl nn::os::YieldThread → bl main+0xecd4 (sleep 50 µs)'),
    (0xeb88, '62e15f94', '53000094', 'zlib stream read (main+0xe970), wait for the next buffer: bl nn::os::YieldThread → bl main+0xecd4 (sleep 50 µs)'),
  ],
}
