# `cpp/pm4-a740` — Adreno 740 PM4 Emitter

Directly `#include`s pinned upstream Mesa generated headers (`85fda3b36405bcaea8bffc64aa4f2651dc90770d`) stored in `third_party/mesa-registers/` (verified bit-exact by `tools/verify_mesa_pin.py`).

Enforces Contract 2 & Contract 3:
- Read-only consumption of immutable `NmCommandBatch` blobs (zero raw pointers, zero resource ownership).
- Bounds-checked auto-segmenting `IbWriter` returning `SegmentedBatch`, splitting only at legal pass boundaries and returning `NM_EMIT_ERR_UNSPLITTABLE_PASS` on over-budget passes.
- The A740 regression suite supports ASan/UBSan and packet comparison with `cffdump`.

## Adreno X2-85 host checks

For chip `0x44070031` the emitter accepts offscreen, single-sample linear
RGBA8/BGRA8 rendering in SYSMEM and a subset of blits. It rejects GMEM
rendering, UBWC, depth/stencil attachments, compute dispatch, indirect
draw-state IBs and scanout. The GMEM plan below is for offline checks.
Offsets are bytes from the start of the 0xfc0000-byte GMEM allocation.
The calculation uses six CCUs and the pinned Mesa `fd6_gmem_cache.h`.

| Plan | BV position | Attributes | Position | CCU color | CCU depth |
| --- | --- | --- | --- | --- | --- |
| SYSMEM | 0xf90000 | 0xed0000 | 0xe70000 | 0xdb0000 | 0xc90000 |
| GMEM | 0xf90000 | 0xf48000 | 0xf24000 | 0xf0c000 | 0xd8c000 |

Run from the repository root with the pinned Mesa checkout alongside it.

```sh
python3 cpp/pm4-a740/tests/run_x2_85.py \
  --mesa-xml ../mesa/src/freedreno/registers/adreno/a6xx.xml
```

The optional XML check expands the A8XX register arrays and 64-bit pairs
and checks every offset allowed by `x2_registers.hpp` and the ten dedicated
CCU/VPC/PC writes in `x2_validate.hpp`. The script builds with ASan and
UBSan, tests the default policy, repeats with fast synchronization and draw
state deduplication disabled, and checks captures and corrupted copies.
Logs are under `../.build/logs/m3-pm4-*.log`.

To record validated batches, set `NM_X2_PM4_CAPTURE_DIR` to an existing
private directory. The emitter writes up to 16 batches per process with
exclusive creation and mode 0600. Each has a serialized `.batch`, one raw
`.<index>.pm4` per IB and a final `.info` marker. For a zero-checksum
in-process batch the exported header gets a CRC32. Captures contain GPU
addresses and inline payloads. They omit BO data and fence results.

Pass `--replay-dir ../.build/dev-capture` to the script to check all
`.info` files recursively, or run the built tool directly.

```sh
../.build/pm4/x2-85-replay ../.build/dev-capture/*.info
```

Replay validates packet structure, register writes, inline VA references
and barriers, then compares every segment with a fresh emission. It runs
entirely on the host. Shader memory accesses, cache visibility, fence
completion and pixel correctness still require device testing.
