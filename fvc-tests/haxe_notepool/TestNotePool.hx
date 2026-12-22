import haxe.Int64;
import underlying.data.chart.MetaNoteCmd;
import underlying.rhythm.NotePool;
import underlying.rhythm.NoteSystem;
import underlying.rhythm.NoteVB.VirtualNote;

class TestNotePool {
	static var checks:Int = 0;
	static var failures:Int = 0;

	static function check(ok:Bool, msg:String) {
		++checks;
		if (!ok) {
			++failures;
			Sys.println("FAIL: " + msg);
		}
	}

	static function id(value:String):Int64 {
		return Int64.parseString(value);
	}

	static function main() {
		var ns = new NoteSystem();
		ns.parent = { scrollSpeed: 1.0 };
		ns.noteSpawner = null;
		var pool = new NotePool(ns);
		var cmd = new MetaNoteCmd();
		cmd.setFields(1.0, 0.5, Int64.ofInt(0));

		// Window crossing the signed 32-bit boundary.
		var base = id("2147483600");
		var count = 2500;
		for (i in 0...count) {
			var key = Int64.add(base, Int64.ofInt(i));
			var note = pool.getNote(0, cmd, key);
			note.globalIndex = key;
			var sus = pool.getSustain(0, note.ref, key);
			check(note != null && pool.peekNote(key) != null, "slot bound " + i);
			check(sus != null, "sustain bound " + i);
		}

		// Recycle the left part of the window.
		var mid = Int64.add(base, Int64.ofInt(1000));
		pool.recycleWindowRange(base, mid);
		for (i in 0...count) {
			var key = Int64.add(base, Int64.ofInt(i));
			check((pool.peekNote(key) != null) == (i >= 1000), "left recycle key " + i);
		}
		check(@:privateAccess pool.inactiveVirtualNotes.length == 1000, "note free stack after left recycle");
		check(@:privateAccess pool.inactiveVirtualSusses.length == 1000, "sustain free stack after left recycle");

		// Bind new ids on the right; note objects must come from the recycled range.
		var newBase = Int64.add(base, Int64.ofInt(count));
		for (i in 0...1000) {
			var key = Int64.add(newBase, Int64.ofInt(i));
			var note = pool.getNote(0, cmd, key);
			var oldKey = note.globalIndex;
			check(Int64.compare(oldKey, base) >= 0 && Int64.compare(oldKey, mid) < 0,
				"rebound note was recycled " + i);
			note.globalIndex = key;
			pool.getSustain(0, note.ref, key);
			check(pool.peekNote(key) != null, "right slot bound " + i);
		}
		check(@:privateAccess pool.inactiveVirtualNotes.length == 0, "note free stack empty after rebind");
		check(@:privateAccess pool.inactiveVirtualSusses.length == 0, "sustain free stack empty after rebind");

		// Recycle every remaining slot.
		pool.recycleWindowRange(mid, Int64.add(newBase, Int64.ofInt(1000)));
		for (i in 0...count)
			check(pool.peekNote(Int64.add(base, Int64.ofInt(i))) == null, "left range gone " + i);
		for (i in 0...1000)
			check(pool.peekNote(Int64.add(newBase, Int64.ofInt(i))) == null, "right range gone " + i);
		check(@:privateAccess pool.virtualNoteSlots.count == 0, "note slots empty");
		check(@:privateAccess pool.virtualSustainSlots.count == 0, "sustain slots empty");

		// Add ids below the current page base, then recycle the prepended range.
		var high = Int64.add(base, Int64.ofInt(2000));
		for (i in 0...300) {
			var key = Int64.add(high, Int64.ofInt(i));
			var note = pool.getNote(0, cmd, key);
			note.globalIndex = key;
			pool.getSustain(0, note.ref, key);
		}
		var low = Int64.add(base, Int64.ofInt(100));
		for (i in 0...500) {
			var key = Int64.add(low, Int64.ofInt(i));
			var note = pool.getNote(0, cmd, key);
			note.globalIndex = key;
			pool.getSustain(0, note.ref, key);
		}
		for (i in 0...500)
			check(pool.peekNote(Int64.add(low, Int64.ofInt(i))) != null, "prepended binding " + i);
		pool.recycleWindowRange(low, Int64.add(low, Int64.ofInt(500)));
		for (i in 0...500)
			check(pool.peekNote(Int64.add(low, Int64.ofInt(i))) == null, "prepended range recycled " + i);
		for (i in 0...300)
			check(pool.peekNote(Int64.add(high, Int64.ofInt(i))) != null, "kept range survives " + i);

		// Large ids with a non-zero high word after reset.
		pool.reset();
		var huge = id("500000000000");
		for (i in 0...2000) {
			var key = Int64.add(huge, Int64.ofInt(i));
			var note = pool.getNote(0, cmd, key);
			note.globalIndex = key;
			pool.getSustain(0, note.ref, key);
			check(pool.peekNote(key) != null, "huge id bound " + i);
		}
		pool.recycleWindowRange(Int64.add(huge, Int64.ofInt(500)), Int64.add(huge, Int64.ofInt(1500)));
		check(pool.peekNote(Int64.add(huge, Int64.ofInt(499))) != null, "huge kept lower");
		check(pool.peekNote(Int64.add(huge, Int64.ofInt(500))) == null, "huge removed lower");
		check(pool.peekNote(Int64.add(huge, Int64.ofInt(1499))) == null, "huge removed upper");
		check(pool.peekNote(Int64.add(huge, Int64.ofInt(1500))) != null, "huge kept upper");
		check(@:privateAccess pool.virtualNoteSlots.count == 1000, "huge slot count after recycle");

		if (failures > 0) {
			Sys.println(failures + "/" + checks + " checks failed");
			Sys.exit(1);
		}
		Sys.println("NotePool Haxe test: " + checks + " checks passed");
	}
}
