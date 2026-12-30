# Chart format layout

- `formats/funkin-view-vibe/` holds the normal chart format headers:
  `chart_format.h`, `decode-contents.h`, `encode-contents.h`,
  `convert-dummy.h`, and `convert-og.h`.
- `formats/funkin-view-chart-editor-code/` holds the editor headers:
  `editor-select-contents.h`, `editor-contents.h`, `editor-copypaste.h`,
  `delete-contents.h`, `editor-undoredo.h`, and `editor-delete.h`.
- `formats/funkin-view-compressed/` is a dummy API clone of
  `funkin-view-vibe/`. It only lists placeholder APIs for a new compressed
  chart format.

# Binary layout (FVC8 v12)

- 16-byte magic `FVC8-SOA-1S-SH12`, then a 144-byte header with 64-bit
  absolute file offsets for lane, type, index, positions, spam tracks, and
  the total file size. Header ranges are `max regular value + 1` (1 when no
  regular notes).
- Data is structure-of-arrays: four containers in fixed order (positions,
  lane, type, index). Every container has a 32-byte header and 32-byte
  directory entries, one per 1-second mini shard.
- Each mini shard has one container per array: a 64-byte shard header
  (`startSec`, `spanSec` = 1.0, `noteCount`, `dataBytes`, reserved) plus
  the shard data.
- Positions are ordered float64 values. Sign bit 0 marks a tap; sign bit 1
  marks a hold and the next float64 is its duration, then the next note
  position follows. Lane is one uint8 per note; type and index are one
  uint32 per note.
- Spam tracks are stored flat at the end: 16-byte header plus 40-byte
  records (`basePos`, `step`, `dur`, `count`, `kindWord`), sorted by
  `basePos`. `kindWord = (idx << 32) | kindLo`.
- Rules: positions map to their shard second, notes are ordered, same
  column strict-interior marker overlaps are rejected, and other columns
  are allowed. Total notes is stored as U128.

# Dependencies used

- [rapidjson](https://github.com/Tencent/rapidjson)
