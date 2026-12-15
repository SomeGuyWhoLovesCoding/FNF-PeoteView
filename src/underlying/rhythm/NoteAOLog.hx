package underlying.rhythm;

import sys.io.File as SysFile;

/**
 * Diagnostic sink for the note ambient-occlusion (AO) fold.
 *
 * Every AO fold site writes one line here: the spawner's 0.05 ms skipper,
 * its 0.1 ms ghost row, and the render-side fold in NoteSystem. The lines
 * are buffered in memory and appended to `noteAO.log` in the working
 * directory a few hundred at a time, so the log costs one file open per
 * batch instead of one per note.
 *
 * `AO KEPT` lines are the interesting ones for leftover overlaps: two
 * notes on the same strumline, column and row that did NOT fold because
 * their type or duration differs — the visible overlap that remains.
 *
 * Set ENABLED to false to switch the log off.
 * @since Development
**/
class NoteAOLog {
	public static var ENABLED:Bool = true;

	// Hard cap so a spam section cannot fill the disk. The line that hits
	// the cap is followed by one truncation note.
	public static var MAX_LINES:Int = 200000;

	static var buf:StringBuf = new StringBuf();
	static var pending:Int = 0;
	static var written:Int = 0;
	static var truncated:Bool = false;

	// Writes a session banner (so the file exists even when no overlap is
	// found) and resets the line cap for the new session.
	public static function begin(msg:String):Void {
		if (!ENABLED) return;
		written = 0;
		pending = 0;
		truncated = false;
		buf = new StringBuf();
		note('# ' + msg);
		flush();
	}

	public static function note(msg:String):Void {
		if (!ENABLED) return;
		if (written + pending >= MAX_LINES) {
			if (!truncated) {
				truncated = true;
				buf.add('noteAO.log: line cap $MAX_LINES reached, further lines dropped\n');
				flush();
			}
			return;
		}
		buf.add(msg);
		buf.add('\n');
		if (++pending >= 256)
			flush();
	}

	public static function line(msg:String):Void {
		note(msg);
	}

	public static function flush():Void {
		if (pending == 0) return;
		final text = buf.toString();
		buf = new StringBuf();
		written += pending;
		pending = 0;
		try {
			final out = SysFile.append('noteAO.log');
			out.writeString(text);
			out.close();
		} catch (e:Dynamic) {
			// A missing or locked log file must never break a frame.
		}
	}
}
