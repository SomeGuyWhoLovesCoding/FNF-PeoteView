package sprites.text;

/**
	A global pool of reusable Text widgets.

	Every Text compiles its own shader program the first time its program is
	added to a display, so creating fresh Text objects across the game is
	slow. The pool keeps released Text objects alive and hands them back out
	for the same display and font, resetting their state first.

	Use `TextPool.acquire(...)` instead of `new Text(...)`, and
	`TextPool.release(text)` instead of `text.dispose()`.
	@since Development
**/
@:publicFields
class TextPool {
	static var free:Array<Text> = [];
	static var created:Int = 0;
	static var reused:Int = 0;

	/** Gets an idle Text for this display and font, or makes a new one. */
	static function acquire(key:String, x:Float, y:Float, display:Display, txt:String = "", font:String = "vcr"):Text {
		var text:Text = null;
		for (i in 0...free.length) {
			var candidate = free[i];
			if (candidate != null && candidate.display == display && candidate.font == font) {
				text = candidate;
				free.splice(i, 1);
				break;
			}
		}
		if (text == null) {
			text = new Text(key, x, y, display, txt, font);
			created++;
			if (txt == null || txt == "")
				text.text = "";
			return text;
		}
		reused++;
		text.resetForPool();
		text.x = x;
		text.y = y;
		text.text = txt != null ? txt : "";
		return text;
	}

	/** Removes a Text from its display and returns it to the pool. */
	static function release(text:Text) {
		if (text == null)
			return;
		text.removeProgram();
		text.resetForPool();
		if (free.indexOf(text) == -1)
			free.push(text);
	}

	/** Number of Text widgets sitting idle in the pool. */
	static function idleCount():Int {
		return free.length;
	}

	/** Drops every pooled Text (only for shutdown / full reset). */
	static function reset() {
		for (t in free) {
			if (t != null)
				t.dispose();
		}
		free = [];
	}
}
