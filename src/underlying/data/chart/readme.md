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

# Dependencies used

- [rapidjson](https://github.com/Tencent/rapidjson)
