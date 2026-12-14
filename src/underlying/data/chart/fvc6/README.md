# FVC6 — sharded chart format

FVC6 is the reference design for the next chart container. It keeps the
engine's 24-byte note record, splits the chart into **independent 32,768-note
shards**, and uses only codecs that beat raw bytes on the shard they are
applied to. The implementation is `fvc6.h`; the tests and benchmark are in
`../test/fvc6_test.cpp`.

```
96-byte file header | 40-byte directory entry per shard | shard payloads
```

A shard is self-contained. It has no arithmetic-coder state, no global
dictionary, and no dependency on any other shard. Opening one shard decodes
exactly one shard; closing it frees that shard's decompressed block.

## 1. The record

The in-memory record never changes:

```c++
struct Note {          // 24 bytes
    double pos;        // seconds, exact source double
    double dur;        // seconds, exact source double, 0 = tap
    uint32_t idx;      // column
    uint32_t kindLo;   // type:24 << 8 | lane:8
};
```

`kindLo` is the same `(type << 8) | lane` word the Haxe `MetaNote` uses. The
decoder writes it directly into this layout; it does not build one object per
note.

## 2. File and shard layout

### File header (96 bytes)

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | magic `FVC6` |
| 4 | 2 | version (1) |
| 6 | 2 | header bytes (96) |
| 8 | 4 | shard note capacity (32768) |
| 12 | 4 | shard count |
| 16 | 8 | note count |
| 24 | 8 | directory offset (96) |
| 32 | 8 | data offset |
| 40 | 8 | total file bytes |
| 48 | 8 | body hash |
| 56 | 4 | flags |
| 60 | 4 | reserved |
| 64 | 32 | reserved |

The header is fixed so a future version can add fields in the reserved area
without moving the directory.

### Directory entry (40 bytes)

| Offset | Size | Field |
|---:|---:|---|
| 0 | 8 | first position (f64 bits) |
| 8 | 8 | last position (f64 bits) |
| 16 | 8 | absolute payload offset |
| 24 | 4 | payload bytes (includes shard header) |
| 28 | 4 | note count |
| 32 | 4 | shard payload hash |
| 36 | 4 | reserved |

The first/last position let the store route a position query without decoding
a shard. The per-shard note counts feed the block and global Fenwick trees,
so an id query maps to a shard with two `O(log n)` prefix searches.

### Shard header (64 bytes)

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | magic `F6S1` |
| 4 | 2 | version (1) |
| 6 | 2 | flags (`position escapes`, `raw positions`, `raw durations`, `raw shard`) |
| 8 | 4 | note count (<= 32768) |
| 12 | 2 | position scale exponent `E` |
| 14 | 2 | constant mask (bit0 idx, bit1 type, bit2 lane, bit3 dur) |
| 16 | 4 | position stream bytes |
| 20 | 4 | duration stream bytes |
| 24 | 4 | index stream bytes |
| 28 | 4 | lane stream bytes |
| 32 | 4 | type stream bytes |
| 36 | 4 | constant index |
| 40 | 4 | constant type (24 bits) |
| 44 | 4 | constant lane |
| 48 | 4 | payload hash |
| 52 | 8 | constant duration bits |
| 60 | 4 | total bytes (header + streams) |

All streams follow the header in the order position, duration, index, lane,
type. Each stream ends on a byte boundary; the decoder reads only its own
declared byte count.

## 3. Position codec

Positions are the expensive field, so this is the only place with a small
dictionary.

1. **Per-shard scale.** `E = 52 - max(exponent(pos))`, clamped to 0..62. This
   turns a chart's decimal seconds into exact integers
   `k = round(pos * 2^E)`. A position is escaped if `k / 2^E` is not the
   original double.
2. **GCD grid.** `G = gcd(|k[i] - k[i-1]|)`, `R = k[0] mod G`. The stream
   carries `q[i] = (k[i] - R) / G`. A 1/16-grid chart has `G` that collapses
   the whole position plane to a few bits per note.
3. **Gap repeat.** For `i >= 2`, one bit says "same gap as the previous
   gap". This is the single most effective position technique on dense
   streams and costs one bit.
4. **Gap dictionary.** Up to 8 most frequent gaps, selected per shard. One
   flag plus `ceil(log2(count))` bits replaces a varint. It wins on
   alternating or repeating rhythm patterns. Its fixed header is at most
   8 varints + 4 bits; the packed-vs-raw comparison below still drops the
   whole position stream if the dictionary cannot pay for itself.
5. **Raw gap fallback.** A signed varint, measured against the previous gap.
6. **Escape plane.** If any position is not exactly representable, a 1-bit
   plane marks escapes and each escaped note appends its raw 64-bit double.
   If the plane plus raws is larger than the raw position stream, the whole
   position stream falls back to 64 bits per note (`kFlagPosRaw`).
7. **Whole-shard raw fallback.** If the assembled shard is not smaller than
   24 bytes/note, the shard is stored as a raw note block. The decoder copies
   it, so a pathological shard can never be larger than raw + 64 bytes.

The encoder compares the packed position bytes with `n * 8` and writes the
smaller one. It never keeps a stream that loses.

## 4. Duration codec

Durations repeat far more than positions. Per shard:

- every note has the same duration -> 8-byte constant, no stream;
- otherwise a bitstream with four choices per note: same as previous, zero
  (tap), dictionary entry (up to 63 distinct durations), raw 64-bit double.

The dictionary is built from the most frequent distinct durations. A shard
with 200k taps costs 1 bit per note; a shard with unique durations falls back
to raw doubles and is compared with the raw fallback.

## 5. Planar index / lane / type

Each of the three fields is encoded as a **plane** and the smallest of three
modes is kept:

| Mode | Payload | Wins when |
|---|---|---|
| 0 palette | 8-bit count, `count * 32`-bit values, `ceil(log2(count))` bits/note | few distinct values |
| 1 bitpack | 8-bit width, `width` bits/note | values fit a narrow range |
| 2 verbatim | 8-bit width (1/3/4), raw little-endian bytes | no bit packing gain |

The plane starts with an 8-bit mode and never stores more than the raw
`n * 4` bytes. A constant field is removed entirely by the shard constant
mask, so a one-lane chart pays zero bytes for lane. The index plane handles
the full 32-bit field (including `0xFFFFFFFF`) with a 32-bit width, not the
old `max+1` wrap.

Planes are why lane/type/index cost ~0.8 bytes/note on normal charts and
~17 bytes/note only on a deliberately wide synthetic shard.

## 6. What was removed, and why

Only techniques that paid for themselves on the reference shapes are kept.

- **Arithmetic/range coding with a shared model.** The FVC5 design used a
  whole-file coder and training dictionaries. It made shards dependent on
  each other, so opening one shard required the coder state and often most
  of the file. On 0.8-byte/note streams the model cost more than it saved.
- **zstd/lz4 per shard.** Frame/block headers are 9-13 bytes; a shard's
  entropy-coded streams are already smaller than one compressed block. The
  codec only falls back to raw, never to a general compressor.
- **Per-note position deltas without a grid.** Plain `pos[i]-pos[i-1]` was
  larger than the GCD grid on quantized charts; the grid subsumes it.
- **Global lane/type dictionaries.** They made shards non-independent.
  Per-shard palettes cost at most 64 values and are cheaper than a global
  table lookup after the first shard.
- **Adaptive Huffman codebooks.** The codebook header (up to 256 symbols)
  was larger than the 32K-note plane it served.

## 7. Dynamic shards

The store keeps a vector of shards plus a two-level directory:

- **Blocks of 256 shards.** Each block has a Fenwick tree over its shard note
  counts. A second Fenwick tree holds the block totals. `id -> (block,
  shard, local)` is two `O(log n)` searches, not a linear scan.
- **Append.** Adds to the last shard until 32,768 notes, then starts a new
  shard. A new shard is appended to the directory; only the last shard is
  dirty.
- **Split.** At 32,769 the shard is cut into 16,384 / 16,385 and the
  directory/Fenwick trees are rebuilt for that block. This bounds the
  memmove of every later insert to 786 KiB.
- **Merge.** A shard under 8,192 notes merges with its neighbour when the
  combined count fits. This prevents a delete-heavy edit from leaving
  thousands of tiny shards.
- **Dirty-only encoding.** `insertNote`/`removeNote`/`setNote` mark one shard
  dirty. `save` re-encodes only dirty shards; untouched shards keep their
  mapped payload bytes.
- **`transformAll`.** Applies a field transform to every shard with a bounded
  open-byte budget: open, transform, re-encode, close, next. Peak memory is
  one shard, not the chart.
- **Memory.** `ensureOpen` reserves 32,768 * 24 bytes once per shard and
  decodes straight into that block. `close` swaps the vector out
  (`std::vector<Note>().swap`), returning the 786 KiB allocation. The LRU
  closes shards by open-byte budget, and `closeAll` asserts open bytes reach
  zero.
- **Load.** The file is memory-mapped. The directory is read without
  decoding payloads. A shard is decoded on first access; a cold open is one
  shard, not the whole file.

The shard size is a deliberate trade: 32K notes = 786 KiB decoded, ~2.8 ms
at the measured 282 MB/s, and 5.46 ms of chart at 6M notes/s. Smaller shards
reduce open latency but add directory/Fenwick overhead; larger shards make
a single edit's memmove and open latency worse. 32K is the point where one
shard still fits comfortably in L2/L3 and a 1M-note chart has only 32
shards.

## 8. 0.03 ms note skip

The note loop used to cross the FFI and draw/judge every note. At 6M notes/s,
0.03 ms is 180 notes — 180 sprites and 180 reads for one visible row.

FVC6 exposes:

```c++
size_t readRun(int64_t id, double window, Note& head);
```

It routes once, opens one shard, and scans forward while the note is within
`window` seconds of the head and has the same clamped lane, type and
duration. It returns the run length and the head note.

The game path mirrors that:

- `MetaNoteCmd.overlapCount` / `overlapTail` carry the run length and last
  global index.
- `File.readCmdSkip(index, out, laneCount, 0.00003)` calls the native
  `getNoteRun`, fills the head fields from the shared scratch slots, and
  advances the caller by the returned count.
- `NoteSpawner.processNotes` does `i += cmd.overlapCount`. A pooled binding
  from the previous frame carries its `overlap` value, so a steady window is
  not re-scanned every frame.
- `NotePool.getNote` copies the count to `VirtualNote.notesInOne`,
  `VirtualNote.addedAlpha` (count - 1) and `MetaNote.overlap`. The shader's
  overlap illusion is `tex.a * color.alpha * (1 + addedAlpha)`.
- `NoteSystem.drawNote` resolves the **whole run** with
  `File.setJudgedRange(head, tail, missed)` — one locked native pass that
  sets the judgement bit and hit flag on every member. No folded note is left
  unjudged.
- `PlayField.hitNote`/`missNote` add `note.overlap` to combo, score, misses
  and accuracy. Health and the Lua/rating callbacks stay one per visual group;
  the counts still match the full chart.

The run is clamped to `top`, so a note the spawn window has not admitted yet
is never folded early. Same-position stacks/chords split by lane/index (the
native scan compares the clamped lane), so a chord is not one run.

## 9. Measurements

Reference machine, MSVC 2022, Release, 1,048,576 notes (the benchmark shape
is a 1/16 grid with repeating durations):

```
file              815,430 bytes   0.778 B/note   (30.9x smaller than 24 B/note)
shards            32              (<= 32,768 notes each)
codec decode      2.785 ms/shard  11.8 M notes/s 282 MB/s
encode            189.1 ms       5.5 M notes/s
save              9.6 ms
load (directory)  0.1 ms         no payload decode
decode all        145.7 ms       7.2 M notes/s   173 MB/s output
sequential read   156.6 ms       6.7 M notes/s   LRU max 24.0 MiB
cold shard open   3.34 ms/shard  235.5 MB/s decoded
insert            43.8 us/note
remove            10.1 us/note
0.03 ms skip      2.9 ms for 32,768 notes -> 182 loop iterations (180x fewer)
```

Codec shapes (bytes/note):

| Shape | B/note |
|---|---:|
| steady 1/16, 32K notes | 0.800 |
| 6M/s burst | 4.686 |
| irregular ms | 8.764 |
| odd durations | 0.799 |
| wide planes | 4.608 |
| duplicate positions | 0.766 |
| field extremes | 9.265 |
| single note | 72 B total |
| empty | 64 B total |

Selection on the 1M chart: 0 raw shards, 0 raw position streams, 0 position
escapes, 0 raw duration streams. Every shard beat its raw fallback; on a
pathological shard the fallbacks still cap the size at raw + header.

Single-note insert/remove is a memmove inside one 786 KiB shard. Bulk edits
should stage notes and rebuild the affected shard once; `transformAll` is the
bounded-memory path for whole-chart field changes. The reference header is
standalone: the live `chart_file_core.cpp` still runs FVC5, and the migration
is a separate step that swaps its `ShardedNoteStore` for this `Store` while
keeping the editor/undo API.

## 10. Test coverage

`../test/fvc6_test.cpp` covers:

- codec round-trips for steady, 6M/s burst, irregular, odd durations, wide
  planes, duplicate positions, field extremes (including `0xFFFFFFFF`),
  single note and empty shard;
- store create/save/load, exact sequential reads, bounds, LRU open-byte
  accounting and full deallocation;
- 30,000 random edits against a reference vector;
- split/merge, `transformAll`, and the 0.03 ms run skip;
- corruption rejection (magic, hash, truncated payload);
- the 1M-note benchmark above.

Build and run:

```
src/underlying/data/chart/test/build_fvc6_test.bat
src/underlying/data/chart/test/fvc6_test.exe
```
