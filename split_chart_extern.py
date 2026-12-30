import re
from pathlib import Path

root = Path("src/underlying/data/chart")
vibe = root / "formats/funkin-view-vibe"
editor = root / "formats/funkin-view-chart-editor-code"

EDITOR_NAMES = {
    "getNotesFromRange", "getRangeNoteAt",
    "getAddedRangeCount", "getAddedRangeLo", "getAddedRangeHi",
    "stageNote", "addNotes", "stageRemovalRange", "removeNotesFromRangeArray", "clearStaged",
    "mirrorNotesFromSelectionRanges", "stageMirrorRange",
    "shiftNotesFromSelectionRanges", "stageShiftRange",
    "stageClipboardRange", "clipboardCopy", "clipboardPaste", "clipboardCount", "clipboardHas", "clipboardClear",
    "captureRemovalSnapshot", "replayRemovalSnapshot", "dropRemovalSnapshot",
    "editorFindNoteAt", "editorFindNoteAtSlot", "editorFindNoteNear", "editorFindNotesNear",
    "editorSnapTimeMs", "editorClampHoldDurationMs", "editorHoldDurationFromCursorMs",
    "editorReplaceNote", "editorNoteType",
    "editorClearSelection", "editorHasSelection", "editorSelectionSize", "editorSelectAll",
    "editorToggleSelected", "editorIsSelected", "editorStageSelectionRange", "editorClearSelectionStage",
    "editorSelectStaged", "editorAddStagedToSelection", "editorSelectionRangeCount",
    "editorSelectionRangeLo", "editorSelectionRangeHi", "editorAdd", "editorRemove",
    "editorRemoveStagedRanges", "editorReplace", "editorCopy", "editorCopyBegin",
    "editorCopyAddMarker", "editorCopyFinish", "editorCut", "editorPaste", "editorMirrorSelection",
    "editorShiftSelection", "editorDeleteSelection", "editorUndo", "editorRedo",
    "editorCanUndo", "editorCanRedo", "editorSetHoldDurationMs", "editorRetypeHeld",
    "editorSpamAdd", "editorSpamUpdate", "editorSpamRemove", "editorSpamCount", "editorSpamIdAt",
    "editorSpamBasePosAt", "editorSpamStepAt", "editorSpamDurAt", "editorSpamCountAt",
    "editorSpamIndexAt", "editorSpamTypeAt", "editorSpamLaneAt", "editorFindNoteByData",
}

# Core API header.
core_src = (vibe / "chart_file_core.cpp").read_text(encoding="utf-8")
start = core_src.index("void core_loadChart")
body = core_src[start:].split("#ifdef CHART_FILE_TEST")[0]
proto = []
i = 0
while i < len(body):
    m = re.search(r"(?m)^([A-Za-z_][A-Za-z0-9_:<>*& ]*?)\b(core_[A-Za-z0-9_]+)\s*\(", body[i:])
    if not m:
        break
    b = body.find("{", i + m.start())
    sig = re.sub(r"\s+", " ", body[i + m.start():b].strip())
    proto.append(sig + ";")
    depth = 0
    j = b
    while j < len(body):
        if body[j] == "{":
            depth += 1
        elif body[j] == "}":
            depth -= 1
            if depth == 0:
                break
        j += 1
    i = j + 1
(vibe / "include/chart_file_core_api.h").write_text(
    "#ifndef CHART_FILE_CORE_API_H\n#define CHART_FILE_CORE_API_H\n#include <cstdint>\n\n"
    + "\n".join(proto) + "\n\n#endif\n", encoding="utf-8")

# Split chart_file.cpp.
def parse_funcs(text, prefix):
    funcs = []
    i = 0
    pat = re.compile(r"(?m)^" + re.escape(prefix) + r"[ \t]+([A-Za-z0-9_]+)\s*\(")
    while True:
        m = pat.search(text, i)
        if not m:
            break
        b = text.find("{", m.start())
        depth = 0
        j = b
        while j < len(text):
            if text[j] == "{":
                depth += 1
            elif text[j] == "}":
                depth -= 1
                if depth == 0:
                    break
            j += 1
        funcs.append((m.group(1), text[m.start():j + 1]))
        i = j + 1
    return funcs

cpp = (vibe / "chart_file.cpp").read_text(encoding="utf-8")
nf, ef = [], []
for name, src in parse_funcs(cpp, ""):
    if name in EDITOR_NAMES or name.startswith("editor"):
        ef.append(src)
    else:
        nf.append(src)
(vibe / "chart_file.cpp").write_text(
    '#include "include/chart_file_core_api.h"\n\n' + "\n\n".join(nf) + "\n", encoding="utf-8")
(editor / "chart_editor.cpp").write_text(
    '#include "../funkin-view-vibe/include/chart_file_core_api.h"\n\n' + "\n\n".join(ef) + "\n", encoding="utf-8")

# Split chart_file_hl.cpp.
hl = (vibe / "chart_file_hl.cpp").read_text(encoding="utf-8")
nhl, ehl, ndef, edef = [], [], [], []
for name, src in parse_funcs(hl, "HL_PRIM"):
    if name in EDITOR_NAMES or name.startswith("editor"):
        ehl.append(src)
    else:
        nhl.append(src)
unclassified = []
for line in hl.splitlines():
    if line.startswith("DEFINE_PRIM("):
        m = re.match(r"DEFINE_PRIM\([^,]+,\s*([A-Za-z0-9_]+)\s*,", line)
        if m:
            if m.group(1) in EDITOR_NAMES or m.group(1).startswith("editor"):
                edef.append(line)
            else:
                ndef.append(line)
        else:
            unclassified.append(line)
    elif line.startswith("#include") or line.startswith("#define HL_NAME"):
        pass
hdr_normal = '#define HL_NAME(n) chart_file_##n\n\n#include "include/chart_file_core_api.h"\n#include <hl.h>\n\n'
hdr_editor = '#define HL_NAME(n) chart_file_##n\n\n#include "../funkin-view-vibe/include/chart_file_core_api.h"\n#include <hl.h>\n\n'
(vibe / "chart_file_hl.cpp").write_text(
    hdr_normal + "\n\n".join(nhl) + "\n\n" + "\n".join(ndef) + "\n", encoding="utf-8")
(editor / "chart_editor_hl.cpp").write_text(
    hdr_editor + "\n\n".join(ehl) + "\n\n" + "\n".join(edef) + "\n", encoding="utf-8")
print("core protos", len(proto))
print("cpp normal", len(nf), "editor", len(ef))
print("hl normal", len(nhl), "editor", len(ehl), "defs", len(ndef), len(edef), "bad", unclassified)
print("hl not defined:", [n for n, _ in parse_funcs(hl, "HL_PRIM") if n not in {re.match(r"DEFINE_PRIM\([^,]+,\s*([A-Za-z0-9_]+)", l).group(1) for l in hl.splitlines() if l.startswith("DEFINE_PRIM(") and re.match(r"DEFINE_PRIM\([^,]+,\s*([A-Za-z0-9_]+)", l)}])
