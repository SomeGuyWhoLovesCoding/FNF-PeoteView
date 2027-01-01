package gameplay;

import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import sprites.RepeatSprite;
import sprites.text.Text;
import menus.handler.KeyCodeConverter;

/**
	A draggable, keyboard + mouse driven form window for the chart editor.

	It draws a title bar (the drag handle), a close corner, one selectable row
	per label and a small hint line at the bottom. Subclasses supply the row
	behavior: which rows are text rows, which rows are numeric or cycle rows,
	and what happens when a value changes or the window closes.

	All rows are drawn by ONE multiline body Text (plus one title Text) instead
	of one Text per row: each Text compiles its own shader when its program is
	added to the display, so 20 separate Texts made opening the window take
	forever.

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

	// --- Elements (plain colored rects + 2 Text widgets) ---
	var backdrop:RepeatSprite;
	var panel:RepeatSprite;
	var titleBar:RepeatSprite;
	var closeButton:RepeatSprite;
	var minButton:RepeatSprite;
	var maxButton:RepeatSprite;
	var minIcons:Array<RepeatSprite> = [];
	var maxIcons:Array<RepeatSprite> = [];
	var closeIcons:Array<RepeatSprite> = [];
	var iconElements:Array<RepeatSprite> = [];
	var title:Text;
	var body:Text;
	var buf:Buffer<RepeatSprite>;
	var prog:CustomProgram;

	// --- Window state ---
	var minimized:Bool = false;
	var maximized:Bool = false;
	var normalX:Int = 0;
	var normalY:Int = 0;
	var normalW:Int = 0;
	var normalH:Int = 0;

	// --- Drag state ---
	var dragging:Bool = false;
	var dragOffX:Int = 0;
	var dragOffY:Int = 0;

	// --- Layout constants ---
	static final TITLE_H:Int = 38;
	static final CLOSE_SZ:Int = 24;
	static final PAD_X:Int = 26;
	static final PAD_TOP:Int = 8;
	static final PAD_BOTTOM:Int = 14;
	static final PANEL_W:Int = 760;
	static final VALUE_X:Int = 330; // only used to pick left/right click half
	static final BODY_SCALE:Float = 0.7;

	var rowH:Int = 30;
	/** First visible row when there are more rows than fit on screen. */
	var scrollRow:Int = 0;
	/** Number of rows that fit on screen at once. */
	var visibleRows:Int = 0;
	/** Floating windows have no dim backdrop and do not close on an outside click. */
	var floating:Bool = false;

	function new(parent:PlayFieldEditorMode, titleText:String, rowLabels:Array<String>) {
		this.parent = parent;
		this.rowLabels = rowLabels;
		var display = parent.field.display;

		for (i in 0...rowLabels.length)
			rowValues.push("");

		buf = new Buffer<RepeatSprite>(32, 2, true);
		prog = new CustomProgram(buf);

		backdrop = new RepeatSprite(0, 0, Main.INITIAL_WIDTH, Main.INITIAL_HEIGHT);
		backdrop.c = 0x000000FF;
		backdrop.c.aF = 0.55;

		title = TextPool.acquire('formTitle' + titleText, 0, 0, display, titleText);
		title.scale = 0.75;
		title.outlineColor = 0x000000FF;
		title.outlineSize = 1;

		body = TextPool.acquire('formBody' + titleText, 0, 0, display, "");
		body.multiline = true;
		body.scale = BODY_SCALE;
		body.color = 0xFFFFFFFF;
		body.outlineColor = 0x000000FF;
		body.outlineSize = 1;
		// Selected row text is drawn in this highlight color with markup markers.
		body.setMarkerPairs([new TextFormatMarkerPair('#SEL#', 0xFFFFD2FF)]);
		body.text = buildBodyString();
		if (body.lineHeight > 0)
			rowH = Std.int(Math.max(1, Math.ceil(body.lineHeight)));
		else
			rowH = 24;

		var rows = rowLabels.length;
		// Cap the visible rows to what fits on screen; extra rows scroll into view.
		var maxFit = Std.int(Math.floor(((Main.INITIAL_HEIGHT - 24 - TITLE_H - PAD_TOP - PAD_BOTTOM) / rowH - 2) / 2));
		if (maxFit < 1)
			maxFit = 1;
		visibleRows = rows < maxFit ? rows : maxFit;
		if (visibleRows < 1)
			visibleRows = 1;
		// Every row takes two lines (row text + a blank style line).
		var panelH = TITLE_H + PAD_TOP + (visibleRows * 2 + 2) * rowH + PAD_BOTTOM;
		var panelX = Std.int((Main.INITIAL_WIDTH - PANEL_W) * 0.5);
		var panelY = Std.int((Main.INITIAL_HEIGHT - panelH) * 0.5);
		normalX = panelX;
		normalY = panelY;
		normalW = PANEL_W;
		normalH = panelH;

		panel = new RepeatSprite(panelX, panelY, normalW, normalH);
		panel.c = 0x181818FF;
		panel.c.aF = 0.95;

		titleBar = new RepeatSprite(panelX, panelY, PANEL_W, TITLE_H);
		titleBar.c = 0x2A2A4FFF;

		closeButton = new RepeatSprite(panelX + PANEL_W - CLOSE_SZ - 6, panelY + 7, CLOSE_SZ, CLOSE_SZ);
		closeButton.c = 0x882020FF;

		minButton = new RepeatSprite(0, 0, CLOSE_SZ, CLOSE_SZ);
		minButton.c = 0x3A5A8AFF;

		maxButton = new RepeatSprite(0, 0, CLOSE_SZ, CLOSE_SZ);
		maxButton.c = 0x8A6A2AFF;

		minIcons = PopupIcons.createMinus();
		maxIcons = PopupIcons.createMaximize(0x8A6A2AFF);
		closeIcons = PopupIcons.createClose();
		for (group in [minIcons, maxIcons, closeIcons])
			for (iconBar in group)
				iconElements.push(iconBar);

		layout();
		setSelectedColors();
	}

	function buildBodyString():String {
		var lines:Array<String> = [];
		var end = scrollRow + visibleRows;
		if (end > rowLabels.length || visibleRows <= 0)
			end = rowLabels.length;
		for (i in scrollRow...end) {
			var label = rowLabels[i];
			var pad = rowLabelPad(i);
			while (label.length < pad)
				label += " ";
			var line = '$label ${rowValues[i]}';
			if (i == rowSelected)
				line = '#SEL#$line#SEL#';
			lines.push(line);
			// Extra newline for style: one blank line between rows.
			lines.push("");
		}
		var description = descriptionText();
		if (description != null && description != "")
			lines.push(description);
		if (hintText != null && hintText != "")
			lines.push(hintText);
		return lines.join("\n");
	}

	function rebuildBody() {
		if (body != null)
			body.text = buildBodyString();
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

	/** Column width of one row label in characters; the row value starts after it. */
	function rowLabelPad(i:Int):Int {
		return 24;
	}

	/** Short description of the selected row or event, shown above the hint line. */
	function descriptionText():String {
		return "";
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
		rebuildBody();
	}

	// -------------------------------------------------------------------
	// Open / close
	// -------------------------------------------------------------------

	function open() {
		if (opened)
			return;
		opened = true;
		editingTextRow = -1;
		minimized = false;
		maximized = false;
		panel.x = normalX;
		panel.y = normalY;
		panel.w = normalW;
		panel.h = normalH;
		scrollRow = 0;
		onOpen();
		updateVisibleRows();
		rebuildBody();
		var display = parent.field.display;
		if (!prog.isIn(display))
			display.addProgram(prog);
		if (!floating)
			buf.addElement(backdrop);
		buf.addElement(panel);
		buf.addElement(titleBar);
		buf.addElement(closeButton);
		buf.addElement(minButton);
		buf.addElement(maxButton);
		for (iconBar in iconElements)
			buf.addElement(iconBar);
		title.addProgram();
		body.addProgram();
		layout();
		setSelectedColors();
		flush();
	}

	function close() {
		if (!opened)
			return;
		opened = false;
		dragging = false;
		minimized = false;
		maximized = false;
		onClose();
		try {
			if (!floating)
				buf.removeElement(backdrop);
			buf.removeElement(panel);
			buf.removeElement(titleBar);
			buf.removeElement(closeButton);
			buf.removeElement(minButton);
			buf.removeElement(maxButton);
			for (iconBar in iconElements)
				buf.removeElement(iconBar);
		} catch (e:Dynamic) {}
		title.removeProgram();
		body.removeProgram();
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
		var oldScroll = scrollRow;
		ensureVisible(index);
		if (index == rowSelected && oldScroll == scrollRow)
			return;
		rowSelected = index;
		rebuildBody();
		setSelectedColors();
		flush();
	}

	/** Scrolls the row list so that `index` is inside the visible window. */
	function ensureVisible(index:Int) {
		if (rowLabels.length == 0) {
			scrollRow = 0;
			return;
		}
		if (visibleRows <= 0 || visibleRows >= rowLabels.length) {
			scrollRow = 0;
			return;
		}
		if (index < scrollRow)
			scrollRow = index;
		if (index >= scrollRow + visibleRows)
			scrollRow = index - visibleRows + 1;
		if (scrollRow < 0)
			scrollRow = 0;
		var maxScroll = rowLabels.length - visibleRows;
		if (scrollRow > maxScroll)
			scrollRow = maxScroll;
	}

	/** Recomputes how many rows fit in the current panel height. */
	function updateVisibleRows() {
		var rows = rowLabels.length;
		var avail = panel.h - TITLE_H - PAD_TOP - PAD_BOTTOM;
		var fit = (avail > 0 && rowH > 0) ? Std.int(Math.floor((avail / rowH - 2) / 2)) : 0;
		if (fit < 1)
			fit = 1;
		visibleRows = rows < fit ? rows : fit;
		if (visibleRows < 1)
			visibleRows = 1;
		ensureVisible(rowSelected);
	}

	/** Collapses the window to its title bar, or restores it. */
	function toggleMinimize() {
		if (minimized) {
			minimized = false;
			panel.w = normalW;
			panel.h = normalH;
			if (panel.y + panel.h > Main.INITIAL_HEIGHT)
				panel.y = Main.INITIAL_HEIGHT - panel.h;
			if (panel.y < 0)
				panel.y = 0;
		} else {
			if (maximized) {
				maximized = false;
				panel.x = normalX;
				panel.y = normalY;
				panel.w = normalW;
				panel.h = normalH;
			}
			minimized = true;
			normalW = panel.w;
			normalH = panel.h;
			panel.h = TITLE_H;
		}
		updateVisibleRows();
		layout();
		rebuildBody();
		flush();
	}

	/** Fills the screen with the window, or restores the normal size. */
	function toggleMaximize() {
		if (maximized) {
			maximized = false;
			panel.x = normalX;
			panel.y = normalY;
			panel.w = normalW;
			panel.h = normalH;
		} else {
			if (!minimized) {
				normalX = panel.x;
				normalY = panel.y;
				normalW = panel.w;
				normalH = panel.h;
			}
			minimized = false;
			maximized = true;
			panel.x = 12;
			panel.y = 12;
			panel.w = Main.INITIAL_WIDTH - 24;
			panel.h = Main.INITIAL_HEIGHT - 24;
		}
		updateVisibleRows();
		layout();
		rebuildBody();
		flush();
	}

	function setSelectedColors() {
		// Selection is drawn as highlighted text inside the body (see buildBodyString).
		// Do NOT touch body.color here: setting it recolors every character and
		// would erase the marker highlight span.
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
			var current = getRowValue(rowSelected);
			if (current.length > 0) {
				current = current.substring(0, current.length - 1);
				setRowValue(rowSelected, current);
				onRowTextChanged(rowSelected, current);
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
		return panel.y + TITLE_H + PAD_TOP + (i - scrollRow) * rowH * 2;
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
		// Minimize / maximize buttons.
		if (lx >= minButton.x && lx <= minButton.x + CLOSE_SZ
			&& ly >= minButton.y && ly <= minButton.y + CLOSE_SZ) {
			toggleMinimize();
			return;
		}
		if (lx >= maxButton.x && lx <= maxButton.x + CLOSE_SZ
			&& ly >= maxButton.y && ly <= maxButton.y + CLOSE_SZ) {
			toggleMaximize();
			return;
		}
		// Title bar: begin a drag (not while maximized).
		if (!maximized && ly >= titleBar.y && ly <= titleBar.y + titleBar.h
			&& lx >= titleBar.x && lx <= titleBar.x + titleBar.w) {
			dragging = true;
			dragOffX = Std.int(lx) - panel.x;
			dragOffY = Std.int(ly) - panel.y;
			return;
		}
	// Rows (visible window only, never while minimized, and only inside
		// the window's horizontal bounds so the text hitbox stays on the menu).
		var rowEnd = scrollRow + visibleRows;
		if (rowEnd > rowLabels.length || visibleRows <= 0)
			rowEnd = rowLabels.length;
		var inRowArea = !minimized && lx >= panel.x && lx <= panel.x + panel.w
			&& ly >= panel.y && ly <= panel.y + panel.h;
		if (inRowArea) for (i in scrollRow...rowEnd) {
			var ry = rowY(i);
			if (ly >= ry && ly < ry + rowH * 2) {
				selectRow(i);
				if (isTextRow(i)) {
					// A click opens the text row for typing.
					editingTextRow = i;
					rowSelected = i;
					rebuildBody();
					setSelectedColors();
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
		// Outside: dismiss, unless this is a floating window.
		if (floating)
			return;
		close();
	}

	function drag(x:Float, y:Float) {
		if (!dragging || !opened || maximized)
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
		else if (visibleRows < rowLabels.length) {
			if (dir > 0 && scrollRow + visibleRows < rowLabels.length)
				ensureVisible(scrollRow + visibleRows);
			else if (dir < 0 && scrollRow > 0)
				ensureVisible(scrollRow - 1);
			if (scrollRow >= 0) {
				rebuildBody();
				setSelectedColors();
				flush();
			}
		}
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
		maxButton.x = closeButton.x - CLOSE_SZ - 4;
		maxButton.y = closeButton.y;
		minButton.x = maxButton.x - CLOSE_SZ - 4;
		minButton.y = closeButton.y;
		var iconCy = closeButton.y + CLOSE_SZ * 0.5;
		PopupIcons.layoutMinus(minIcons, minButton.x + CLOSE_SZ * 0.5, iconCy);
		PopupIcons.layoutMaximize(maxIcons, maxButton.x + CLOSE_SZ * 0.5, iconCy);
		PopupIcons.layoutClose(closeIcons, closeButton.x + CLOSE_SZ * 0.5, iconCy);
		title.x = px + PAD_X;
		title.y = py + 9;
		body.x = px + PAD_X;
		body.y = py + TITLE_H + PAD_TOP;
		if (body != null)
			body.alpha = minimized ? 0 : 1;
		if (backdrop != null) {
			backdrop.w = minimized ? 0 : Main.INITIAL_WIDTH;
			backdrop.h = minimized ? 0 : Main.INITIAL_HEIGHT;
		}
	}

	function flush() {
		try {
			// Floating windows do not add the backdrop to the buffer.
			if (!floating)
				buf.updateElement(backdrop);
			buf.updateElement(panel);
			buf.updateElement(titleBar);
			buf.updateElement(closeButton);
			buf.updateElement(minButton);
			buf.updateElement(maxButton);
			for (iconBar in iconElements)
				buf.updateElement(iconBar);
			buf.update();
		} catch (e:Dynamic) {}
	}

	function update(deltaTime:Float) {}

	function dispose() {
		close();
		if (title != null)
			TextPool.release(title);
		if (body != null)
			TextPool.release(body);
		title = null;
		body = null;
		try
			buf.clear()
		catch (e:Dynamic) {}
		buf = null;
		prog = null;
		backdrop = null;
		panel = null;
		titleBar = null;
		closeButton = null;
		minButton = null;
		maxButton = null;
		minIcons = [];
		maxIcons = [];
		closeIcons = [];
		iconElements = [];
	}
}
