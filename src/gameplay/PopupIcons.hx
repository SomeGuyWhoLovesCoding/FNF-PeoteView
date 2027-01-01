package gameplay;

import sprites.RepeatSprite;

/**
	Draws the popup window button icons with plain colored bars:
	  - minimize: one horizontal minus bar
	  - maximize: a box outline (outer square + inner face-colored square)
	  - close: two crossing diagonal arrows that form an X
	@since Development
**/
@:publicFields
class PopupIcons {
	static inline var ICON_COLOR:Int = 0xF0F0F0FF;

	static function bar():RepeatSprite {
		var b = new RepeatSprite(0, 0, 0, 0);
		b.c = ICON_COLOR;
		b.r = 0;
		return b;
	}

	static function createMinus():Array<RepeatSprite> {
		return [bar()];
	}

	static function createMaximize(faceColor:Int):Array<RepeatSprite> {
		var outer = bar();
		var inner = bar();
		inner.c = faceColor;
		return [outer, inner];
	}

	static function createClose():Array<RepeatSprite> {
		var bars:Array<RepeatSprite> = [];
		// [0] and [1]: the two diagonal shafts.
		// [2..5]: the arrowhead arms (horizontal + vertical for each top corner).
		for (i in 0...6)
			bars.push(bar());
		return bars;
	}

	static function place(b:RepeatSprite, cx:Float, cy:Float, w:Int, h:Int, r:Float = 0) {
		b.w = w;
		b.h = h;
		b.x = Std.int(Math.round(cx - w * 0.5));
		b.y = Std.int(Math.round(cy - h * 0.5));
		b.r = r;
	}

	static function layoutMinus(bars:Array<RepeatSprite>, cx:Float, cy:Float) {
		if (bars.length < 1)
			return;
		place(bars[0], cx, cy, 12, 2);
	}

	static function layoutMaximize(bars:Array<RepeatSprite>, cx:Float, cy:Float) {
		if (bars.length < 2)
			return;
		place(bars[0], cx, cy, 12, 12);
		place(bars[1], cx, cy, 8, 8);
	}

	static function layoutClose(bars:Array<RepeatSprite>, cx:Float, cy:Float) {
		if (bars.length < 6)
			return;
		var d = 5.6; // distance from center to each shaft tip
		var arm = 4.0;
		place(bars[0], cx, cy, 16, 2, 45);
		place(bars[1], cx, cy, 16, 2, -45);
		// Top-left arrowhead: arms go right and down from the tip.
		place(bars[2], cx - d + arm * 0.5, cy - d, Std.int(arm), 2, 0);
		place(bars[3], cx - d, cy - d + arm * 0.5, 2, Std.int(arm), 0);
		// Top-right arrowhead: arms go left and down from the tip.
		place(bars[4], cx + d - arm * 0.5, cy - d, Std.int(arm), 2, 0);
		place(bars[5], cx + d, cy - d + arm * 0.5, 2, Std.int(arm), 0);
	}
}
