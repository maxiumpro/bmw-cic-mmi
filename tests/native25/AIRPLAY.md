# Identity weights and speculative PCI transfers

This branch is a source experiment for the native decoder. It keeps CarPlay
at 1280 × 480 and preserves the mirroring negotiation. A 1040 × 480
landscape image uses the usual 2560-byte display pitch. The experiments
keep the original signal, colour transform, padding and 40 KiB PCI limit.

## Independent controls

* `C64AVC_SKIP_IDENTITY_WP=1` is the default here. For P slices a
  reference can have a weight table but still request exactly the input
  samples. Given weight 2^d and offset zero, the rounding term is less
  than 2^d. The luma shortcut is per reference. Both chroma components
  must request identity to skip the interleaved loop. The slice syntax,
  `wp_active`, motion vectors and row reuse checks stay unchanged. A
  stream with weighting disabled already skips those functions.
* `RGBOUT_EARLY_BAND_ROWS=0` is the default. Nonzero heights from 48
  through 320 in steps of 16 enable a single optional prefix. The bench
  comparison uses 160 as a maximum. The number of rows can shrink if
  decoding has already progressed past that point. Build with both
  switches set to zero to reproduce the parent decoder.
* This is a compile-time experiment. It does not add an installer option
  or re-enable a legacy settings file.

## Ownership rules

The old 2026.12.15 implementation exits if `RW.live` is already handling
rows. This experiment uses that path directly, after the decoder finalizes
each group and strip conversion finishes. It does not convert the same
rows twice. It will not launch if a picture waits, a transfer still owns
the engine, the destination is not retired, or the host is stale.

The first observation of a safe acknowledgement can happen while the
previous complete job is running. A prediction about the next destination
is valid only for that sequence and configuration. Recheck after 17 ms
and after the earlier job finishes. Keep the three-buffer rule at both
observations. The guard assumes the original refresh timing and requires
validation with real scanout and host acknowledgements before use.

The prefix owns its staging surface until collected. It writes only the
busy marker and selected completed rows. The destination stays dirty.
Only the final job can publish the new sequence. It omits an already
transferred group only when the prefix succeeded and still describes that
exact picture and destination. The ordinary job restores the full dirty
set after a late failure. On a cancellation timeout, keep the old job
pinned and refuse new setup until it can be reaped. A detached completion
does not touch the retired mailbox. The old surface may need to stay
parked in this failure mode.

## Desktop checks

Run from the repository root with Clang, Python and FFmpeg. The historical
test needs commit `bf880fd` locally. The comparison needs `b8040c4`.

```sh
python tests/native25/run.py --motion
python tests/native25/bands.py --history
python tests/native25/bands.py --weights
python tests/native25/bands.py --height 160 --asan
```

The history fixture forces eligibility and compares the same callback
with normal row conversion active and inactive. The PCI tests use the
existing fake bus. They cover both widths, stale or changed host data,
busy and stopped jobs, early termination, sequence publication, untouched
padding, replacement, late failures, and cancellation before each prefix
descriptor. They do not validate QNX, physical display timing, audio
arbitration or a phone. Useful comparisons should hold the input bitstream
fixed, separate weighting from band scheduling, count dropped and replaced
pictures, and track both presentation delay and growing queue length. A
lower presentation delay alone cannot establish a higher frame rate.
