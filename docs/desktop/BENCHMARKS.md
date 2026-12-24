<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# BENCHMARKS — bounded-operation microbenchmarks

`benchmarks/microbench.cpp` measures the hot paths of the desktop subsystem
outside the pod: protocol framing, envelope codec, `DesktopState::applyTree`,
clipboard selection. Standalone — no pod, no i3. Clipboard runs against a
**private Xvfb** (display `:97`, 640x480) per the `clipboard_test` convention;
host `:0` is never touched (GUARDRAILS G1).

## Build & run

```sh
g++ -std=c++20 -Wall -Wextra -Werror -O2 -pipe -Iinclude \
    benchmarks/microbench.cpp $(DESKTOP_SRC of mk/desktop.mk) \
    -lX11 -lXext -lXtst -lpng -o /tmp/microbench
Xvfb :97 -screen 0 640x480x24 &   # then DISPLAY=:97 /tmp/microbench
```

(One-shot whole-target link, same shape as `mk/desktop.mk` test rules.)

## Environment

| | |
|---|---|
| CPU | AMD Ryzen 7 3800X, 8 cores / 16 threads |
| Kernel | 7.3.7-zen1-1-zen |
| Compiler | g++, `-O2` (same flags as shipped binaries) |
| Date | 2026-12-18 |

## Results (µs/op; throughput where bytes dominate)

| ID | Operation | Result |
|----|-----------|--------|
| B1 | frame roundtrip, 129 B metadata | 0.152 µs — 6 568 kops/s |
| B2 | frame roundtrip, 1 024 104 B metadata | 1 710.9 µs — 570.8 MiB/s |
| B3 | frame roundtrip, 8 MiB binary | 8 149.3 µs — 981.7 MiB/s |
| B4 | `parseRequest` (desktop_click, 121 B) | 1.34 µs |
| B5 | `encodeResponse` (110 B out) | 0.87 µs |
| B6 | `parseRequest` (~1 MiB desktop_type) | 3 954.5 µs — 247.0 MiB/s |
| B7 | `applyTree`, 1 window (fresh state) | 0.82 µs |
| B8 | `applyTree`, 1 window (idempotent) | 0.80 µs |
| B7 | `applyTree`, 10 windows (fresh) | 4.37 µs |
| B8 | `applyTree`, 10 windows (idempotent) | 4.52 µs |
| B7 | `applyTree`, 50 windows (fresh) | 19.27 µs |
| B8 | `applyTree`, 50 windows (idempotent) | 19.89 µs |
| B9 | clipboard `setText` (64 B) | 3.25 µs |
| B10 | clipboard `setText` (16 KiB) | 3.35 µs |
| B11 | clipboard `getText` roundtrip (64 B) | 1 085.9 µs |

## Reading

- **Control plane is effectively free.** Small-frame roundtrips (B1) and
  request/response codec (B4/B5) sit in the sub-1.5 µs range: the daemon can
  service thousands of metadata ops/s on one core with headroom to spare.
  Window-tree sync (B7/B8) scales linearly (~0.4 µs/window) and idempotent
  re-application costs nothing extra — safe to push full trees at any
  practical window count.
- **Bulk paths are copy-bandwidth-bound, not algorithm-bound.** B2/B3/B6
  track ~0.5–1 GiB/s of serialized bytes; the cost is memcpy + parse work
  proportional to payload, which is the expected shape for framing + JSON.
  At 8 MiB binary frames (~30 fps of 1080p raw would be ~250 MB/s) the
  binary channel has ≥3× headroom; PNG-compressed capture is far inside it.
- **Clipboard `getText` is X-roundtrip-bound, not CPU-bound.** B11 (~1.1 ms)
  is dominated by the selection ownership/transfer protocol, not by our code
  (B9/B10 show the copy side is ~3 µs). Nothing to optimize in the daemon.
- **No hot spot warrants change.** Every bounded operation is O(payload)
  with a small constant; the system's real limits are X11 and the VNC path,
  not this code.

## Reproduction policy

Re-run after any change to `protocol.cpp`, `state.cpp`, `json.cpp`, or
`clipboard.cpp` and update the table + date here. Numbers are single-run
medians of the bench's own repetition loop; treat ±10 % as noise.