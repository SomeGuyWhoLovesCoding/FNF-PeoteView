from pathlib import Path

core = Path("src/underlying/data/chart/chart_file_core.cpp")
text = core.read_text(encoding="utf-8")
new_block = Path(".freebuff/soa_block_new.txt").read_text(encoding="utf-8")
start = text.index("struct SoaBlock {")
end_marker = "\nusing FileNoteVisitor"
end = text.index(end_marker, start)
updated = text[:start] + new_block + text[end:]
core.write_text(updated, encoding="utf-8", newline="")
print("replaced", end - start, "bytes with", len(new_block))
