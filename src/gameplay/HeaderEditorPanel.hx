package gameplay;

import lime.app.Application;
import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import sprites.RepeatSprite;
import sprites.text.Text;
import sys.io.File;
using StringTools;
import underlying.data.chart.HeaderFile;
import underlying.data.chart.HeaderFile.HeaderActorText;

private typedef HeaderRow = {
	label:String,
	get:Void->String,
	set:String->Bool
};

@:publicFields
class HeaderEditorPanel {
	static inline var VISIBLE_ROWS:Int = 13;
	static inline var SAVE_INTERVAL_SECONDS:Float = 1.0;
	static inline var PANEL_X:Int = 70;
	static inline var PANEL_Y:Int = 24;
	static inline var PANEL_W:Int = 1140;
	static inline var PANEL_H:Int = 672;

	var parent(default, null):PlayFieldEditorMode;
	var opened(default, null):Bool = false;

	var backdrop:RepeatSprite;
	var panel:RepeatSprite;
	var titleBar:RepeatSprite;
	var title:Text;
	var body:Text;
	var footer:Text;
	var buf:Buffer<RepeatSprite>;
	var prog:CustomProgram;

	var doc:HeaderFile;
	var rows:Array<HeaderRow> = [];
	var filePath:String = "header.txt";
	var lastSavedText:String = "";
	var lastWriteStatus:String = "unchanged";
	var message:String = "";

	var selected:Int = 0;
	var topRow:Int = 0;
	var editing:Bool = false;
	var editBuffer:String = "";
	var editCursor:Int = 0;
	var editOriginal:String = "";
	var checkAccumulator:Float = 0.0;
	var inputAttached:Bool = false;
	var initialInstrumental:String = "";
	var initialVoices:String = "";
	var initialMania:String = "";
	var reloadRequested:Bool = false;

	function new(parent:PlayFieldEditorMode) {
		this.parent = parent;
		final display = parent.field.display;
		buf = new Buffer<RepeatSprite>(4, 2, true);
		prog = new CustomProgram(buf);

		backdrop = new RepeatSprite(0, 0, Main.INITIAL_WIDTH, Main.INITIAL_HEIGHT);
		backdrop.c = 0x000000FF;
		backdrop.c.aF = 0.68;

		panel = new RepeatSprite(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
		panel.c = 0x181A26FF;
		panel.c.aF = 0.97;

		titleBar = new RepeatSprite(PANEL_X, PANEL_Y, PANEL_W, 54);
		titleBar.c = 0x2A2A4FFF;

		title = new Text('headerEditorTitle', PANEL_X + 24, PANEL_Y + 10, display, 'CHART HEADER: $filePath');
		title.scale = 0.9;
		title.outlineColor = 0x000000FF;
		title.outlineSize = 1;

		body = new Text('headerEditorBody', PANEL_X + 24, PANEL_Y + 78, display, '', 'inconsolata');
		body.multiline = true;
		body.scale = 0.95;
		body.outlineColor = 0x000000FF;
		body.outlineSize = 1;

		footer = new Text('headerEditorFooter', PANEL_X + 24, PANEL_Y + PANEL_H - 44, display, '', 'inconsolata');
		footer.scale = 0.62;
		footer.color = 0xB8C8E8FF;
		footer.outlineColor = 0x000000FF;
		footer.outlineSize = 1;
	}

	static function isPositiveNumber(text:String):Bool {
		if (!~/^[0-9]+(\.[0-9]+)?$/.match(text))
			return false;
		final value = Std.parseFloat(text);
		return value > 0 && value != Math.POSITIVE_INFINITY && value != Math.NEGATIVE_INFINITY;
	}

	static function isSignedNumber(text:String):Bool {
		if (!~/^-?[0-9]+(\.[0-9]+)?$/.match(text))
			return false;
		final value = Std.parseFloat(text);
		return value == value && value != Math.POSITIVE_INFINITY && value != Math.NEGATIVE_INFINITY;
	}

	static function isInteger(text:String):Bool {
		return ~/^-?[0-9]+$/.match(text);
	}

	static function intInRange(text:String, min:Int, max:Int):Bool {
		if (!isInteger(text))
			return false;
		final value = Std.parseInt(text);
		return value >= min && value <= max;
	}

	static function validTimeSignature(text:String):Bool {
		if (!~/^[0-9]+\/[0-9]+$/.match(text))
			return false;
		final parts = text.split("/");
		final a = Std.parseInt(parts[0]);
		final b = Std.parseInt(parts[1]);
		return a > 0 && b > 0;
	}

	static function noCommaNonEmpty(text:String):Bool {
		return text.length > 0 && text.indexOf(",") < 0;
	}

	function addRow(label:String, get:Void->String, set:String->Bool):Void {
		rows.push({ label: label, get: get, set: set });
	}

	function addActorRows(actor:HeaderActorText, number:Int):Void {
		addRow('Character $number Name', () -> actor.name, (v:String) -> {
			if (!noCommaNonEmpty(v))
				return false;
			actor.name = v;
			return true;
		});
		addRow('Character $number Role', () -> actor.role, (v:String) -> {
			if (!noCommaNonEmpty(v))
				return false;
			actor.role = v;
			return true;
		});
		addRow('Character $number Copy', () -> actor.copy ? "true" : "false", (v:String) -> {
			final lower = v.toLowerCase();
			if (lower != "true" && lower != "false")
				return false;
			actor.copy = lower == "true";
			return true;
		});
		addRow('Character $number Pos X', () -> actor.posX, (v:String) -> {
			if (!isInteger(v))
				return false;
			actor.posX = v;
			return true;
		});
		addRow('Character $number Pos Y', () -> actor.posY, (v:String) -> {
			if (!isInteger(v))
				return false;
			actor.posY = v;
			return true;
		});
		addRow('Character $number Cam X', () -> actor.camX, (v:String) -> {
			if (!isInteger(v))
				return false;
			actor.camX = v;
			return true;
		});
		addRow('Character $number Cam Y', () -> actor.camY, (v:String) -> {
			if (!isInteger(v))
				return false;
			actor.camY = v;
			return true;
		});
	}

	function buildRows():Void {
		rows = [];
		addRow("Title", () -> doc.title, (v:String) -> {
			if (v.length == 0)
				return false;
			doc.title = v;
			return true;
		});
		addRow("Artist", () -> doc.artist, (v:String) -> {
			doc.artist = v;
			return true;
		});
		addRow("Genres", () -> doc.genres, (v:String) -> {
			doc.genres = v;
			return true;
		});
		addRow("Speed", () -> doc.speed, (v:String) -> {
			if (!isPositiveNumber(v))
				return false;
			doc.speed = v;
			final speed = Std.parseFloat(v);
			if (parent != null && parent.field != null && speed > 0)
				parent.field.scrollSpeed = speed;
			return true;
		});
		addRow("BPM", () -> doc.bpm, (v:String) -> {
			if (!isPositiveNumber(v))
				return false;
			doc.bpm = v;
			return true;
		});
		addRow("Time Signature", () -> doc.timeSignature, (v:String) -> {
			if (!validTimeSignature(v))
				return false;
			doc.timeSignature = v;
			return true;
		});
		addRow("Stage", () -> doc.stage, (v:String) -> {
			doc.stage = v;
			return true;
		});
		addRow("Instrumental", () -> doc.instrumental, (v:String) -> {
			doc.instrumental = v;
			return true;
		});
		addRow("Voices", () -> doc.voices, (v:String) -> {
			doc.voices = v;
			return true;
		});
		addRow("Mania", () -> doc.mania, (v:String) -> {
			if (!intInRange(v, 1, 256))
				return false;
			doc.mania = v;
			return true;
		});
		addRow("Difficulty", () -> doc.difficulty, (v:String) -> {
			if (!intInRange(v, 1, 8))
				return false;
			doc.difficulty = v;
			return true;
		});
		addRow("Game Over Theme", () -> doc.gameOverTheme, (v:String) -> {
			doc.gameOverTheme = v;
			return true;
		});
		addRow("Game Over BPM", () -> doc.gameOverBpm, (v:String) -> {
			if (!isPositiveNumber(v))
				return false;
			doc.gameOverBpm = v;
			return true;
		});
		for (i in 0...doc.actors.length)
			addActorRows(doc.actors[i], i + 1);
		if (selected >= rows.length)
			selected = rows.length > 0 ? rows.length - 1 : 0;
	}

	function displayValue(value:String):String {
		if (value.length <= 42)
			return value;
		return value.substr(0, 39) + "...";
	}

	function needsEditorReload():Bool {
		return doc != null && (doc.instrumental != initialInstrumental || doc.voices != initialVoices || doc.mania != initialMania);
	}

	function maybeRequestReload():Void {
		if (reloadRequested || parent == null || !needsEditorReload())
			return;
		reloadRequested = true;
		parent.reloadEditorSession();
	}

	function refresh():Void {
		if (rows.length == 0) {
			body.text = "(no editable fields)";
			return;
		}
		if (selected < topRow)
			topRow = selected;
		if (selected >= topRow + VISIBLE_ROWS)
			topRow = selected - VISIBLE_ROWS + 1;
		if (topRow > rows.length - VISIBLE_ROWS)
			topRow = rows.length - VISIBLE_ROWS;
		if (topRow < 0)
			topRow = 0;
		final lines:Array<String> = [];
		final last = Std.int(Math.min(rows.length, topRow + VISIBLE_ROWS));
		for (i in topRow...last) {
			final mark = i == selected ? "> " : "  ";
			if (editing && i == selected) {
				final before = editBuffer.substr(0, editCursor);
				final after = editBuffer.substr(editCursor);
				lines.push('$mark${rows[i].label}: $before|$after');
			} else {
				lines.push('$mark${rows[i].label}: ${displayValue(rows[i].get())}');
			}
		}
		body.text = lines.join("\n");
		final msg = message != "" ? '$message | ' : "";
		footer.text = '${msg}${lastWriteStatus} | auto-save: 1s | Enter edit/commit | ESC cancel/close | F3 close';
		title.text = 'CHART HEADER: $filePath';
	}

	function flush():Void {
		try {
			buf.updateElement(backdrop);
			buf.updateElement(panel);
			buf.updateElement(titleBar);
			buf.update();
		} catch (e:Dynamic) {}
	}

	function applyLiveEdit():Bool {
		if (rows.length == 0)
			return false;
		final ok = rows[selected].set(editBuffer.trim());
		message = ok ? "" : "invalid value";
		return ok;
	}

	function beginEdit():Void {
		if (rows.length == 0)
			return;
		editing = true;
		editOriginal = rows[selected].get();
		editBuffer = editOriginal;
		editCursor = editBuffer.length;
		message = "";
		refresh();
	}

	function cancelEdit():Void {
		if (!editing)
			return;
		rows[selected].set(editOriginal);
		editing = false;
		message = "";
		refresh();
	}

	function commitEdit():Bool {
		if (!editing)
			return true;
		if (!applyLiveEdit()) {
			refresh();
			return false;
		}
		editing = false;
		saveIfDirty();
		maybeRequestReload();
		refresh();
		return true;
	}

	function saveIfDirty():Void {
		if (doc == null)
			return;
		final text = doc.serialize();
		if (text == lastSavedText)
			return;
		try {
			File.saveContent(filePath, text);
			lastSavedText = text;
			lastWriteStatus = "saved";
			Chart.reloadHeader();
		} catch (e:Dynamic) {
			lastWriteStatus = "save failed";
		}
		refresh();
	}

	function attachInput():Void {
		if (inputAttached)
			return;
		inputAttached = true;
		final window = Application.current.window;
		window.onTextInput.add(onTextInput);
		window.textInputEnabled = true;
	}

	function detachInput():Void {
		if (!inputAttached)
			return;
		inputAttached = false;
		final window = Application.current.window;
		window.onTextInput.remove(onTextInput);
		window.textInputEnabled = false;
	}

	function onTextInput(text:String):Void {
		if (!opened || !editing)
			return;
		var clean = "";
		for (i in 0...text.length) {
			final code = text.charCodeAt(i);
			if (code >= 32 && code <= 126)
				clean += String.fromCharCode(code);
		}
		if (clean == "")
			return;
		editBuffer = editBuffer.substr(0, editCursor) + clean + editBuffer.substr(editCursor);
		editCursor += clean.length;
		applyLiveEdit();
		refresh();
	}

	function open():Void {
		if (opened)
			return;
		final display = parent.field.display;
		final dir = Chart.header != null && Chart.header.dir != null ? Chart.header.dir : "";
		filePath = dir != "" ? '$dir/header.txt' : 'header.txt';
		doc = HeaderFile.load(filePath);
		lastSavedText = doc.serialize();
		lastWriteStatus = "loaded";
		message = "";
		selected = 0;
		topRow = 0;
		editing = false;
		checkAccumulator = 0.0;
		initialInstrumental = doc.instrumental;
		initialVoices = doc.voices;
		initialMania = doc.mania;
		reloadRequested = false;
		buildRows();
		opened = true;
		if (!prog.isIn(display))
			display.addProgram(prog);
		buf.addElement(backdrop);
		buf.addElement(panel);
		buf.addElement(titleBar);
		title.addProgram();
		body.addProgram();
		footer.addProgram();
		attachInput();
		refresh();
		flush();
	}

	function close():Void {
		if (!opened)
			return;
		if (editing) {
			if (!applyLiveEdit())
				cancelEdit();
			else
				editing = false;
		}
		saveIfDirty();
		maybeRequestReload();
		detachInput();
		opened = false;
		try {
			buf.removeElement(backdrop);
			buf.removeElement(panel);
			buf.removeElement(titleBar);
		} catch (e:Dynamic) {}
		title.removeProgram();
		body.removeProgram();
		footer.removeProgram();
		final display = parent.field.display;
		if (prog.isIn(display))
			display.removeProgram(prog);
	}

	function handleKey(code:KeyCode, mod:KeyModifier):Void {
		if (!opened)
			return;
		if (code == KeyCode.F3) {
			close();
			return;
		}
		if (editing) {
			if (code == KeyCode.ESCAPE) {
				cancelEdit();
				return;
			}
			if (code == KeyCode.RETURN || code == KeyCode.RETURN2 || code == KeyCode.NUMPAD_ENTER) {
				commitEdit();
				return;
			}
			if (code == KeyCode.BACKSPACE) {
				if (editCursor > 0) {
					editBuffer = editBuffer.substr(0, editCursor - 1) + editBuffer.substr(editCursor);
					editCursor--;
					applyLiveEdit();
					refresh();
				}
				return;
			}
			if (code == KeyCode.DELETE) {
				if (editCursor < editBuffer.length) {
					editBuffer = editBuffer.substr(0, editCursor) + editBuffer.substr(editCursor + 1);
					applyLiveEdit();
					refresh();
				}
				return;
			}
			if (code == KeyCode.LEFT) {
				if (editCursor > 0)
					editCursor--;
				refresh();
				return;
			}
			if (code == KeyCode.RIGHT) {
				if (editCursor < editBuffer.length)
					editCursor++;
				refresh();
				return;
			}
			if (code == KeyCode.HOME) {
				editCursor = 0;
				refresh();
				return;
			}
			if (code == KeyCode.END) {
				editCursor = editBuffer.length;
				refresh();
				return;
			}
			return;
		}
		if (code == KeyCode.ESCAPE) {
			close();
			return;
		}
		if (rows.length == 0)
			return;
		if (code == KeyCode.UP) {
			selected = (selected + rows.length - 1) % rows.length;
			refresh();
			return;
		}
		if (code == KeyCode.DOWN) {
			selected = (selected + 1) % rows.length;
			refresh();
			return;
		}
		if (code == KeyCode.PAGE_UP) {
			selected = Std.int(Math.max(0, selected - VISIBLE_ROWS));
			refresh();
			return;
		}
		if (code == KeyCode.PAGE_DOWN) {
			selected = Std.int(Math.min(rows.length - 1, selected + VISIBLE_ROWS));
			refresh();
			return;
		}
		if (code == KeyCode.RETURN || code == KeyCode.RETURN2 || code == KeyCode.NUMPAD_ENTER) {
			beginEdit();
			return;
		}
	}

	function update(deltaTime:Float):Void {
		if (!opened)
			return;
		checkAccumulator += deltaTime / 1000.0;
		if (checkAccumulator < SAVE_INTERVAL_SECONDS)
			return;
		checkAccumulator -= SAVE_INTERVAL_SECONDS;
		if (checkAccumulator > SAVE_INTERVAL_SECONDS)
			checkAccumulator = 0.0;
		saveIfDirty();
	}

	function dispose():Void {
		close();
		title.dispose();
		body.dispose();
		footer.dispose();
		title = null;
		body = null;
		footer = null;
		try
			buf.clear()
		catch (e:Dynamic) {}
		buf = null;
		prog = null;
		backdrop = null;
		panel = null;
		titleBar = null;
		rows = null;
		doc = null;
	}
}
