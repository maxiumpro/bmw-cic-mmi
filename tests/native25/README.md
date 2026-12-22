# Native 25 fps experiment

## Continuous motion and PCI follow-up

The comparison for this round uses e0040cd as the control. Both builds
receive the same Annex B units and register a row-end yield callback as
the CIC adapter does. This replaces an earlier direct-NAL desktop test
that bypassed the start-code scanner and did not track the refill base.
Do not compare wall times across those two harnesses.

* The decoder checks eight bytes for zero candidates and keeps a scalar
  tail. If the input window and RBSP have equal lengths there was no
  emulation-prevention byte to remove. The new position can be advanced
  directly, recovering the zero suffix from the original input even after
  the shared L2 window has been overwritten. Other windows still use the
  existing byte-accurate scan.
* At full width the decoder batches contiguous bottom edges into two L2
  copies. The smaller width still copies each line independently. No
  decoder layout or assembly offsets change.
* The dense PCI path checks four mask words for 120 groups. At the
  default 40 KiB it builds the same 30 full-width data transfers. The
  optional RGBOUT_PCI_60K=1 experiment builds 20. Both keep the three
  control descriptors and publish the ready marker last. Both use 480
  data transfers for 1040 active pixels in a 1280-wide surface. The test
  profile can increase the time another PCI client waits for one segment.
  Keep the default until actual bus and audio deadlines are measured.

Run the end-to-end host comparison and the separate helper measurements
from this branch with the previous commit available locally.

```sh
python tests/native25/run.py --previous --pci60 --long --runs 4
python tests/native25/run.py --previous --pci60 --kernels --runs 7
python tests/native25/run.py --pci60 --asan
```

The optional profile runs once per clip to check the payload and count
segments. The fake bus cannot price interrupts. The helper test measures
a 32 KiB prefix scan, a 6,000-byte window advance without escapes, and
the two full-frame descriptor plans. It also exercises escaped windows,
short buffers, partial row maps and simulated cancellation and abort before
each transfer. Ordinary stress runs overwrite bitstream scratch every
fifth row callback. A lower helper time alone does not predict frame rate.
The optional sanitizer run needs the Clang AddressSanitizer runtime on
the executable search path. Exclude instrumented runs from timing data.

## First-round row reuse

The branch keeps the 1280 × 480 CarPlay view and the existing 2560-byte output pitch.
AirPlay keeps the upstream aspect ratio negotiation. A landscape phone can send
1040 × 480 into that surface. The test treats the unused bytes as protected padding.
No change to Wi-Fi, audio, H.264 reference decoding, the frame queue, PCI layout or
the rules for overwriting a surface. This branch contains source and host tests only.

## Changes

* Limit pending-map updates to the row callback's own groups. The final partial
  group is included. Publish immediately when converting in place.
* Use the decoder's conservative P-skip map after the split-row fix. A row
  callback can skip colour packing and strip DMA only for a consecutive committed
  picture with matching format and geometry, when the selected staging area
  already holds the correct strips. A decoder error, changed transform, stale
  destination, or picture abandoned partway forces normal work where required.
  No encoded pictures are discarded by this change.
* After a picture with less than 1/8 reusable height, stop collecting hints for
  three pictures. This is a cost heuristic only. Untracked pictures still use
  full comparisons. Set RGBOUT_ROW_REUSE=0 at compile time for a control run
  that retains the smaller map walks.
* The optional CPLSET/mirrorfps.txt controls only the AirPlay mirroring offer.
  It accepts one decimal number from 5 through 60, e.g. 25. Absent or invalid
  values inherit maxfps.txt. The stock file in this branch still contains 25.
  The requested ceiling does not measure delivery.

## Reproduce on a desktop

Use Clang, Python 3.10+ and FFmpeg with libx264. On Windows use a configured
C development shell with Clang, lld and the Windows SDK. For the comparison,
the git checkout needs the base revision and the split-row commit.

```sh
python tests/native25/run.py
python tests/native25/run.py --compare --runs 3 --long
```

The runner generates synthetic 25 fps I/P H.264 streams. It compares the
decoder output with FFmpeg NV12, checks packed pixels against the scalar
reference, and checks each output written through the simulated PCI interface.
It cycles all three surfaces and holds the previous staging frame during two
of every five pictures. Additional passes abandon partial updates at row 188,
invalidate pending maps and switch colour matrices. The checker independently
tests 20,000 map intervals and exercises the mirroring limit reader in isolation.

The dashboard clip has a moving interval between still screens. Its average
does not measure just the animation. Each timing is the mean over the entire
clip. Compare medians across alternating runs. Timed decoding includes row
callbacks, but excludes the reference checks, presentation and PCI completion.
The long mode needs about 1.4 GB free and generates one minute at each width.

## What still needs target measurements

The desktop C decoder differs from the scheduled C64x assembly, especially
the cost of checking P-skip. The runner syntax-checks the decoder wrappers
and drives the row callback from a test harness. It does not run a QNX plugin,
an iPhone, the target assembly, a physical bus or the display. The target
link and memory budget, real playback, audio sync and stalls are unverified.

For a future bench test compare identical content with reuse off and on.
Use continuous motion and read the log's presentation rate over consecutive
50-flip windows, dropped frames, arrival-to-flip time and backlog. Check that
the backlog does not grow, the audio remains synchronized and a change of
source recovers. At 25 fps each pipelined stage must keep up with one frame
every 40 ms on average. An idle picture may produce no flips by design.
