package gameplay;

import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import sprites.RepeatSprite;
import sprites.text.Text;
import menus.handler.KeyCodeConverter;

/**
	A draggable, keyboard + mouse driven form window for the chart editor.

	It draws a title bar (the drag handle), a close corner, one selectable row
	per label (label column + value column) and a small hint line at the bottom.
	Subclasses supply the row behavior: which rows are text rows, which rows are
	numeric or cycle rows, and what happens when a value changes or the window
	closes.

	The window does NOT pause the playfield (Main skips update+render while
	paused). Every editor input path checks `opened` first and routes keys and
	mouse input here instead.
	@since Development
**/
@:publicFields
class EditorFormPopup {
	var parent(default, null):PlayFieldEditorMode;

	var opened(default, null):Bool = false;

	var rowLabels:Array<String> = [];
	var rowValues:Array<String> = [];
	var rowSelected:Int = 0;
	/** Row currently open for typing, or -1. A text row only types after a mouse click on it. */
	var editingTextRow:Int = -1;
	var hintText:String = "";

	// --- Elements (plain colored rects + Text widgets) ---
	var backdrop:RepeatSprite;
	var panel:RepeatSprite;
	var titleBar:RepeatSprite;
	var closeButton:RepeatSprite;
	var rowHighlight:RepeatSprite;
	var title:Text;
	var labelTexts:Array<Text> = [];
	var valueTexts:Array<Text> = [];
	var hint:Text;
	var buf:Buffer<RepeatSprite>;
	var prog:CustomProgram;

	// --- Drag state ---
	var dragging:Bool = false;
	var dragOffX:Int = 0;
	var dragOffY:Int = 0;

	// --- Layout constants ---
	static final TITLE_H:Int = 38;
	static final CLOSE_SZ:Int = 24;
	static final ROW_H:Int = 34;
	static final PAD_X:Int = 26;
	static final PAD_TOP:Int = 8;
	static final PANEL_W:Int = 760;
	static final VALUE_X:Int = 330;
	static final HINT_H:Int = 34;

	function new(parent:PlayFieldEditorMode, titleText:String, rowLabels:Array<String>) {
		this.parent = parent;
		this.rowLabels = rowLabels;
		var display = parent.field.display;

		buf = new Buffer<RepeatSprite>(6, 2, true);
		prog = new CustomProgram(buf);

		backdrop = new RepeatSprite(0, 0, Main.INITIAL_WIDTH, Main.INITIAL_HEIGHT);
		backdrop.c = 0x000000FF;
		backdrop.c.aF = 0.55;

		var rows = rowLabels.length;
		var panelH = TITLE_H + PAD_TOP + rows * ROW_H + HINT_H;
		var panelX = Std.int((Main.INITIAL_WIDTH - PANEL_W) * 0.5);
		var panelY = Std.int((Main.INITIAL_HEIGHT - panelH) * 0.5);

		panel = new RepeatSprite(panelX, panelY, PANEL_W, panelH);
		panel.c = 0x181818FF;
		panel.c.aF = 0.95;

		titleBar = new RepeatSprite(panelX, panelY, PANEL_W, TITLE_H);
		titleBar.c = 0x2A2A4FFF;

		closeButton = new RepeatSprite(panelX + PANEL_W - CLOSE_SZ - 6, panelY + 7, CLOSE_SZ, CLOSE_SZ);
		closeButton.c = 0x882020FF;

		rowHighlight = new RepeatSprite(panelX + 10, panelY + TITLE_H + PAD_TOP, PANEL_W - 20, ROW_H - 2);
		rowHighlight.c = 0x333366FF;
		rowHighlight.c.aF = 0.9;

		title = new Text('formTitle' + titleText, 0, 0, display, titleText);
		title.scale = 0.75;
		title.outlineColor = 0x000000FF;
		title.outlineSize = 1;

		for (i in 0...rows) {
			var label = new Text('formLabel$titleText${i}', 0, 0, display, rowLabels[i]);
			label.scale = 0.7;
			label.outlineColor = 0x000000FF;
			label.outlineSize = 1;
			labelTexts.push(label);

			var value = new Text('formValue$titleText${i}', 0, 0, display, "");
			value.scale = 0.7;
			value.outlineColor = 0x000000FF;
			value.outlineSize = 1;
			valueTexts.push(value);
			rowValues.push("");
		}

		hint = new Text('formHint' + titleText, 0, 0, display, hintText);
		hint.scale = 0.5;
		hint.color = 0xB0B0B0FF;
		hint.outlineColor = 0x000000FF;
		hint.outlineSize = 1;

		layout();
		setSelectedColors();
	}

	// -------------------------------------------------------------------
	// Subclass hooks
	// -------------------------------------------------------------------

	function isTextRow(i:Int):Bool {
		return false;
	}

	function isNumericRow(i:Int):Bool {
		return false;
	}

	function isCycleRow(i:Int):Bool {
		return false;
	}

	function isActionRow(i:Int):Bool {
		return false;
	}

	/** LEFT/RIGHT or wheel on a numeric row. */
	function adjustRow(i:Int, dir:Int, big:Bool) {}

	/** LEFT/RIGHT or wheel on a cycle row (e.g. event type). */
	function cycleRow(i:Int, dir:Int) {}

	/** A printable character was added or BACKSPACE removed a character. */
	function onRowTextChanged(i:Int, text:String) {}

	/** Click on an action row. Return true to close the window after. */
	function onRowActivated(i:Int):Bool {
		return false;
	}

	/** ENTER. Return true to close the window after. */
	function onConfirm():Bool {
		return true;
	}

	/** Called when the window opens (fill the working values here). */
	function onOpen() {}

	/** Called when the window closes (save / apply / reload here). */
	function onClose() {}

	// -------------------------------------------------------------------
	// Value helpers
	// -------------------------------------------------------------------

	function getRowValue(i:Int):String {
		return i >= 0 && i < rowValues.length ? rowValues[i] : "";
	}

	function setRowValue(i:Int, value:String) {
		if (i < 0 || i >= rowValues.length)
			return;
		if (value == null)
			value = "";
		rowValues[i] = value;
		var t = valueTexts[i];
		if (t != null)
			t.text = value;
	}

	// -------------------------------------------------------------------
	// Open / close
	// -------------------------------------------------------------------

	function open() {
		if (opened)
			return;
		opened = true;
		editingTextRow = -1;
		onOpen();
		if (hint != null)
			hint.text = hintText;
		var display = parent.field.display;
		if (!prog.isIn(display))
			display.addProgram(prog);
		buf.addElement(backdrop);
		buf.addElement(panel);
		buf.addElement(titleBar);
		buf.addElement(rowHighlight);
		buf.addElement(closeButton);
		title.addProgram();
		for (t in labelTexts)
			t.addProgram();
		for (t in valueTexts)
			t.addProgram();
		hint.addProgram();
		layout();
		setSelectedColors();
		flush();
	}

	function close() {
		if (!opened)
			return;
		opened = false;
		dragging = false;
		onClose();
		try {
			buf.removeElement(backdrop);
			buf.removeElement(panel);
			buf.removeElement(titleBar);
			buf.removeElement(rowHighlight);
			buf.removeElement(closeButton);
		} catch (e:Dynamic) {}
		title.removeProgram();
		for (t in labelTexts)
			t.removeProgram();
		for (t in valueTexts)
			t.removeProgram();
		hint.removeProgram();
		var display = parent.field.display;
		if (prog.isIn(display))
			display.removeProgram(prog);
	}

	function toggle() {
		if (opened)
			close();
		else
			open();
	}

	// -------------------------------------------------------------------
	// Input
	// -------------------------------------------------------------------

	function selectRow(index:Int) {
		var count = rowLabels.length;
		if (count == 0)
			return;
		while (index < 0)
			index += count;
		index %= count;
		editingTextRow = -1;
		if (index == rowSelected)
			return;
		rowSelected = index;
		setSelectedColors();
		layout();
		flush();
	}

	function setSelectedColors() {
		var highlightOn = rowHighlight != null;
		if (rowHighlight != null) {
			rowHighlight.w = highlightOn ? PANEL_W - 20 : 0;
		}
		for (i in 0...labelTexts.length) {
			var selected = i == rowSelected;
			labelTexts[i].color = selected ? 0xFFFFFFFF : 0xC0C0C0FF;
			if (i < valueTexts.length)
				valueTexts[i].color = selected ? 0xFFFFA0FF : 0xE0E0E0FF;
		}
	}

	function handleKey(code:KeyCode, mod:KeyModifier) {
		if (!opened)
			return;
		var controls = SaveData.state.controls;
		if (code == KeyCode.ESCAPE) {
			close();
			return;
		}
		// Block the back keybind while a popup is open (BACKSPACE still deletes
		// text when a text row is open for typing).
		if (code == controls.ui.back && code != KeyCode.BACKSPACE)
			return;
		if (code == KeyCode.RETURN || code == KeyCode.NUMPAD_ENTER || code == controls.ui.accept) {
			if (onConfirm())
				close();
			return;
		}
		if (code == controls.ui.up) {
			selectRow(rowSelected - 1);
			Main.current.playScrollSound();
			return;
		}
		if (code == controls.ui.down) {
			selectRow(rowSelected + 1);
			Main.current.playScrollSound();
			return;
		}
		if (code == KeyCode.TAB) {
			var dir = (mod & KeyModifier.SHIFT) != 0 ? -1 : 1;
			selectRow(rowSelected + dir);
			Main.current.playScrollSound();
			return;
		}
		if (code == controls.ui.left) {
			if (isCycleRow(rowSelected))
				cycleRow(rowSelected, -1);
			else if (isNumericRow(rowSelected))
				adjustRow(rowSelected, -1, (mod & KeyModifier.SHIFT) != 0);
			return;
		}
		if (code == controls.ui.right) {
			if (isCycleRow(rowSelected))
				cycleRow(rowSelected, 1);
			else if (isNumericRow(rowSelected))
				adjustRow(rowSelected, 1, (mod & KeyModifier.SHIFT) != 0);
			return;
		}
		if (code == KeyCode.BACKSPACE) {
			if (!isTextRow(rowSelected) || editingTextRow != rowSelected)
				return;
			{
				var current = getRowValue(rowSelected);
				if (current.length > 0) {
					current = current.substring(0, current.length - 1);
					setRowValue(rowSelected, current);
					onRowTextChanged(rowSelected, current);
				}
			}
			return;
		}
		if (isTextRow(rowSelected) && editingTextRow == rowSelected) {
			var ch = keyToChar(code, mod);
			if (ch != null) {
				var current = getRowValue(rowSelected);
				if (current.length < 96) {
					current += ch;
					setRowValue(rowSelected, current);
					onRowTextChanged(rowSelected, current);
				}
			}
		}
	}

	static function keyToChar(code:KeyCode, mod:KeyModifier):Null<String> {
		var shift = (mod & KeyModifier.SHIFT) != 0;
		switch (code) {
			case KeyCode.SPACE:
				return " ";
			case KeyCode.PERIOD:
				return ".";
			case KeyCode.COMMA:
				return ",";
			case KeyCode.SLASH:
				return "/";
			case KeyCode.MINUS:
				return shift ? "_" : "-";
			case KeyCode.UNDERSCORE:
				return "_";
			case KeyCode.SEMICOLON:
				return shift ? ":" : ";";
			case KeyCode.COLON:
				return ":";
			case KeyCode.LEFT_BRACKET:
				return "[";
			case KeyCode.RIGHT_BRACKET:
				return "]";
			case KeyCode.BACKSLASH:
				return "\\";
			case KeyCode.EQUALS:
				return shift ? "+" : "=";
			case KeyCode.PLUS:
				return "+";
			default:
		}
		var name = KeyCodeConverter.getKeyName(code);
		if (name == null || name.length != 1)
			return null;
		var c = name;
		if (c >= "A" && c <= "Z")
			return shift ? c : c.toLowerCase();
		if (c >= "0" && c <= "9")
			return c;
		// Single-character symbols (SHIFT already applied by the key code).
		return c;
	}

	/** True when (x, y) is inside the panel, in display-local coordinates. */
	function hitPanel(lx:Float, ly:Float):Bool {
		return lx >= panel.x && lx <= panel.x + panel.w
			&& ly >= panel.y && ly <= panel.y + panel.h;
	}

	function rowY(i:Int):Int {
		return panel.y + TITLE_H + PAD_TOP + i * ROW_H;
	}

	function click(x:Float, y:Float) {
		if (!opened)
			return;
		var peoteView = Main.current.peoteView;
		var display = parent.field.display;
		var lx = display.localX(x, peoteView);
		var ly = display.localY(y, peoteView);

		// Close corner.
		if (lx >= closeButton.x && lx <= closeButton.x + CLOSE_SZ
			&& ly >= closeButton.y && ly <= closeButton.y + CLOSE_SZ) {
			close();
			return;
		}
		// Title bar: begin a drag.
		if (ly >= titleBar.y && ly <= titleBar.y + titleBar.h
			&& lx >= titleBar.x && lx <= titleBar.x + titleBar.w) {
			dragging = true;
			dragOffX = Std.int(lx) - panel.x;
			dragOffY = Std.int(ly) - panel.y;
			return;
		}
		// Rows.
		for (i in 0...rowLabels.length) {
			var ry = rowY(i);
			if (ly >= ry && ly < ry + ROW_H) {
				selectRow(i);
				if (isTextRow(i)) {
					// A click opens the text row for typing (click again keeps it open).
					editingTextRow = i;
					rowSelected = i;
					setSelectedColors();
					layout();
					flush();
					return;
				}
				editingTextRow = -1;
				if (isActionRow(i)) {
					if (onRowActivated(i))
						close();
					return;
				}
				if (isCycleRow(i)) {
					var mid = panel.x + VALUE_X + 180;
					cycleRow(i, lx < mid ? -1 : 1);
					return;
				}
				if (isNumericRow(i)) {
					var mid = panel.x + VALUE_X + 180;
					adjustRow(i, lx < mid ? -1 : 1, false);
					return;
				}
				return;
			}
		}
		// Inside the panel otherwise: keep open.
		if (hitPanel(lx, ly))
			return;
		// Outside: dismiss.
		close();
	}

	function drag(x:Float, y:Float) {
		if (!dragging || !opened)
			return;
		var peoteView = Main.current.peoteView;
		var display = parent.field.display;
		var lx = display.localX(x, peoteView);
		var ly = display.localY(y, peoteView);
		var nx = Std.int(lx) - dragOffX;
		var ny = Std.int(ly) - dragOffY;
		nx = Std.int(Math.max(0, Math.min(nx, Main.INITIAL_WIDTH - panel.w)));
		ny = Std.int(Math.max(0, Math.min(ny, Main.INITIAL_HEIGHT - panel.h)));
		if (nx == panel.x && ny == panel.y)
			return;
		panel.x = nx;
		panel.y = ny;
		layout();
		flush();
	}

	function release(x:Float, y:Float) {
		dragging = false;
	}

	function wheel(deltaY:Float) {
		if (!opened)
			return;
		var dir = deltaY < 0 ? 1 : -1;
		if (isCycleRow(rowSelected))
			cycleRow(rowSelected, dir);
		else if (isNumericRow(rowSelected))
			adjustRow(rowSelected, dir, false);
	}

	// -------------------------------------------------------------------
	// Visual / lifecycle
	// -------------------------------------------------------------------

	function layout() {
		if (panel == null)
			return;
		var px = panel.x;
		var py = panel.y;
		titleBar.x = px;
		titleBar.y = py;
		titleBar.w = panel.w;
		titleBar.h = TITLE_H;
		closeButton.x = px + panel.w - CLOSE_SZ - 6;
		closeButton.y = py + 7;
		title.x = px + PAD_X;
		title.y = py + 9;
		for (i in 0...labelTexts.length) {
			var ry = rowY(i);
			labelTexts[i].x = px + PAD_X;
			labelTexts[i].y = ry + 6;
			valueTexts[i].x = px + VALUE_X;
			valueTexts[i].y = ry + 6;
		}
		hint.x = px + PAD_X;
		hint.y = rowY(rowLabels.length) + 6;
		rowHighlight.x = px + 10;
		rowHighlight.y = rowY(rowSelected);
		rowHighlight.w = PANEL_W - 20;
		rowHighlight.h = ROW_H - 2;
	}

	function flush() {
		try {
			buf.updateElement(backdrop);
			buf.updateElement(panel);
			buf.updateElement(titleBar);
			buf.updateElement(rowHighlight);
			buf.updateElement(closeButton);
			buf.update();
		} catch (e:Dynamic) {}
	}

	function update(deltaTime:Float) {}

	function dispose() {
		close();
		if (title != null)
			title.dispose();
		for (t in labelTexts)
			if (t != null)
				t.dispose();
		for (t in valueTexts)
			if (t != null)
				t.dispose();
		if (hint != null)
			hint.dispose();
		title = null;
		labelTexts = [];
		valueTexts = [];
		hint = null;
		try
			buf.clear()
		catch (e:Dynamic) {}
		buf = null;
		prog = null;
		backdrop = null;
		panel = null;
		titleBar = null;
		closeButton = null;
		rowHighlight = null;
	}
}
