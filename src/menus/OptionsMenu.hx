package menus;

import underlying.overlay.OptionsDisplay.OptionsCategorySelection;
import input2action.ActionMap;
import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import lime.ui.MouseButton;
import lime.ui.MouseWheelMode;
import menus.handler.MenuInput;

/**
        The options submenu.
        This is where you can change the game's settings, such as controls, preferences, and gameplay options.
        It is responsible for rendering the options menu and updating it based on the player's input.

        The only navigation hint left is the "tab" sprite pinned 5 pixels in
        from the top-right corner of the screen — TAB switches categories, and
        so does clicking the invisible area around the sprite (LEFT = next,
        RIGHT = previous, wrapping around at the ends).
        (It replaces the old bottom navigation-hint text and the top-right
        description text.)
        @since Development
**/
@:publicFields
class OptionsMenu extends MenuInput {
        static var display(default, null):CustomDisplay;
        static var optionsBuf(default, null):Buffer<OptionsSprite>;
        static var optionsProg(default, null):CustomProgram;

        static inline var CATEGORY_COUNT = 4;

        // --- The "tab" hint sprite ---
        // A pixel-art key cap pinned 5 pixels in from the top-right corner of
        // the options screen. It reads "tab", and TAB is the key that switches
        // categories. The texture is 30x14 pixels of art — twice the original
        // resolution, with 5px-wide glyphs, so the text stays readable — and
        // it is rendered at four times that size (120x56; nearest-neighbor
        // filtering keeps the pixels crisp). An invisible, padded click area
        // around it switches categories like the TAB key does: LEFT for the
        // next category, RIGHT for the previous one, both wrapping around at
        // the ends like the keyboard navigation.
        static inline var TAB_HINT_WIDTH = 30;
        static inline var TAB_HINT_HEIGHT = 14;
        static inline var TAB_HINT_MARGIN = 5;
        static inline var TAB_HINT_SCALE = 4;
        static inline var TAB_HINT_CLICK_PADDING = 10;
        static inline var TAB_HINT_TEXTURE_NAME:String = "optionsTabHintPixelTex";
        static var tabHintBuf(default, null):Buffer<OptionsTabHintSprite>;
        static var tabHintProg(default, null):CustomProgram;
        static var tabHintSprite(default, null):OptionsTabHintSprite;

        var categoryNav(default, null):Navigation = new Navigation();
        var optionsNav(default, null):Navigation = new Navigation();

        var shiftHeld:Bool = false;
        var ctrlHeld:Bool = false;

        static var optionsDisplay(default, null):OptionsDisplay;

        static function init(disp:CustomDisplay) {
                display = disp;

                if (optionsBuf == null) {
                        optionsBuf = new Buffer<OptionsSprite>(15);
                        optionsProg = new CustomProgram(optionsBuf);

                        display.addProgram(optionsProg);
                        display.removeProgram(optionsProg);
                }

                createTabHint();
        }

        /** Creates the pixel-art "tab" texture in code, like the noteskin grid. */
        static function createTabHint() {
                if (tabHintProg != null)
                        return;
                // Fail soft: the hint is purely cosmetic. If anything in the texture
                // or program setup goes wrong, disable it rather than crash the menu.
                try {
                        createTabHintUnsafe();
                } catch (e:Dynamic) {
                        tabHintProg = null;
                        tabHintBuf = null;
                        tabHintSprite = null;
                        trace('Warning: options tab hint disabled (' + e + ')');
                }
        }

        static function createTabHintUnsafe() {
                var width = TAB_HINT_WIDTH;
                var height = TAB_HINT_HEIGHT;
                var pixels = haxe.io.Bytes.alloc(width * height * 4);
                for (y in 0...height) {
                        for (x in 0...width) {
                                var idx = (y * width + x) * 4;
                                var border = x == 0 || y == 0 || x == width - 1 || y == height - 1;
                                pixels.set(idx, border ? 24 : 8);
                                pixels.set(idx + 1, border ? 24 : 8);
                                pixels.set(idx + 2, border ? 30 : 12);
                                pixels.set(idx + 3, 210);
                        }
                }
                // Lowercase glyphs drawn as 5px-wide string bitmaps ("#" = letter
                // pixel), baseline-aligned on row 11: t and b get 10-row
                // ascenders, a is 7-row x-height. The content is 3 glyphs * 5
                // + 2 gaps * 2 = 19px wide, centered in the 28px inner width.
                var glyphs:Array<Array<String>> = [
                        // t: stem, crossbar on row 4, foot curving right at the baseline
                        ["..#..", "..#..", "####.", "..#..", "..#..", "..#..", "..#..", "..#..", "..#..", "..##."],
                        // a: arch, bowl closing mid-letter, right stem to the baseline
                        [".###.", "#...#", "#...#", "#####", "....#", "....#", "....#"],
                        // b: ascender stem, bowl from row 4 down to the baseline
                        ["#....", "#....", "####.", "#...#", "#...#", "#...#", "#...#", "#...#", "#...#", "####."]
                ];
                var glyphX = [5, 12, 19];
                var glyphY = [2, 5, 2];
                for (g in 0...glyphs.length) {
                        var rows = glyphs[g];
                        for (gy in 0...rows.length) {
                                var row = rows[gy];
                                for (gx in 0...row.length) {
                                        if (row.charAt(gx) != "#")
                                                continue;
                                        var idx = ((glyphY[g] + gy) * width + glyphX[g] + gx) * 4;
                                        pixels.set(idx, 235);
                                        pixels.set(idx + 1, 235);
                                        pixels.set(idx + 2, 245);
                                        pixels.set(idx + 3, 255);
                                }
                        }
                }
                var textureData = new TextureData(width, height, TextureFormat.RGBA);
                textureData.bytes = pixels;
                // Same manual-texture flow as the noteskin editor's grid texture: a
                // power-of-two texture with no eager GL binding — the texture binds to
                // the GL context lazily when its program is added to the display.
                var texture = new Texture(width, height, null, {
                        format: TextureFormat.RGBA,
                        powerOfTwo: true,
                        smoothExpand: false,
                        smoothShrink: false
                });
                texture.setData(textureData);
                TextureSystem.pool.set(TAB_HINT_TEXTURE_NAME, texture);

                tabHintBuf = new Buffer<OptionsTabHintSprite>(1);
                tabHintProg = new CustomProgram(tabHintBuf);
                OptionsTabHintSprite.init(tabHintProg, TAB_HINT_TEXTURE_NAME, texture);
                tabHintSprite = new OptionsTabHintSprite();
                // Four times the art size; the clip stays 30x14 so the texture
                // simply stretches across the quad (crisp, nearest-filtered).
                tabHintSprite.w = TAB_HINT_WIDTH * TAB_HINT_SCALE;
                tabHintSprite.h = TAB_HINT_HEIGHT * TAB_HINT_SCALE;
                tabHintSprite.x = Main.INITIAL_WIDTH - (TAB_HINT_WIDTH * TAB_HINT_SCALE) - TAB_HINT_MARGIN;
                tabHintSprite.y = TAB_HINT_MARGIN;
                // addElement writes the element into the buffer's CPU-side bytes;
                // the GPU upload happens when the program joins the display
                // (Buffer.setNewGLContext -> createGLBuffer uploads the whole
                // buffer). Calling buf.update() here would crash — it needs a GL
                // context, which the buffer doesn't have until then (the same
                // chicken-and-egg Text.safeUpdate guards against).
                tabHintBuf.addElement(tabHintSprite);
        }

        function new() {
                if (optionsDisplay == null) {
                        optionsDisplay = new OptionsDisplay(this);
                }
                optionsDisplay.closed = false;
                optionsDisplay.reload(cast optionsNav.value());
                // The shared alphabet/info text programs were pre-warmed while
                // building/loading the menu above; detach them until open() so
                // the shared topDisplay does not render them while options is
                // closed (open() adds them back before optionsProg/tabHint).
                optionsDisplay.hidePrograms();

                actions = [
                        Controls.Action.UI_LEFT => {action: left},
                        Controls.Action.UI_RIGHT => {action: right},
                        Controls.Action.UI_UP => {action: up},
                        Controls.Action.UI_DOWN => {action: down},
                        Controls.Action.UI_BACK => {action: back},
                        Controls.Action.UI_ACCEPT => {action: enter}
                ];
                mode = ControlsMode.OPTIONS;
        }

        var alphaLerp:Float = 0.0;

        override function update(deltaTime:Float) {
                // alphaLerp decays asymptotically and never reaches an exact 0.0, so shutting
                // down only at `== 0.0` would leave the options overlay rendering for minutes
                // (and thrashes CPU while playing a song). Tear it down once it's invisible.
                if (!opened && alphaLerp <= 0.001) {
                        shutDown();
                        return;
                }

                var ratio = Math.min(deltaTime * 0.015, 1.0);
                if (ratio == 1)
                        ratio = (1 / lime.app.Application.current.window.frameRate) * 0.015; // When loading the options menu the first time it gets stuck at 1.0 for a single frame

                alphaLerp = Tools.lerp(alphaLerp, opened ? 1.0 : 0.0, ratio);

                // The "tab" hint fades in/out with the menu. While the controls
                // display is in mania binding mode the whole options display is
                // half-transparent to make room for the mania input readout —
                // the hint dims along with everything else.
                if (tabHintSprite != null && tabHintBuf != null) {
                        var dim = 1.0;
                        var cd = optionsDisplay != null ? optionsDisplay.controlsDisplay : null;
                        if (cd != null && cd.bindingMania)
                                dim = 0.5;
                        tabHintSprite.c.aF = alphaLerp * dim;
                        tabHintSprite.c.luminanceF = alphaLerp * dim;
                        // updateElement is GL-guarded internally; a bare
                        // buf.update() needs the GL context and would crash
                        // before the program has joined the display.
                        tabHintBuf.updateElement(tabHintSprite);
                }

                optionsDisplay.update(deltaTime);
        }

        override function open() {
                optionsDisplay.closed = false;
                active = opened = true;
                shiftHeld = false;

                alphaLerp = 0.0;

                // topDisplay is shared with the pause/countdown layer, so the
                // options programs (shared alphabet + info text first, then
                // options/tab hint) join it only while the menu is open.
                optionsDisplay.showPrograms();
                if (!optionsProg.isIn(display)) {
                        display.addProgram(optionsProg);
                }
                if (tabHintProg != null && !tabHintProg.isIn(display)) {
                        display.addProgram(tabHintProg);
                }

                Main.current.stateMachine.setFocus(this);
        }

        override function close() {
                var mm = Main.current.mainMenu;
                var pf = Main.current.playField;

                optionsDisplay.closed = true;

                if (mm != null) {
                        MainMenu.selectedAlpha = 1.0;
                        Main.current.stateMachine.setFocus(mm);
                } else if (pf != null) {
                        var pauseScreen = pf.pauseScreen;
                        Main.current.stateMachine.setFocus(null);
                        pauseScreen.onOptionsMenuClose();
                }

                opened = false;
        }

        function back(isDown:Bool, param:Int) {
                if (!isDown)
                        return;

                var controlsDisplay = optionsDisplay.controlsDisplay;

                // Make sure to cancel any active binding before closing
                if (controlsDisplay.binding || controlsDisplay.bindingMania) {
                        controlsDisplay.cancelBinding();
                        return;
                }

                close();
                Main.current.playCancelSound();
        }

        function getOptionCountofState() {
                var result = 0;

                switch ((categoryNav.value() : OptionsCategorySelection)) {
                        case CONTROLS:
                                result = ControlsDisplay.controlLabels.length;
                        case PREFERENCES:
                                result = PreferencesDisplay.prefsStr.length;
                        case GAMEPLAY:
                                result = GraphicsDisplay.graphicsStr.length;
                        case AUDIO:
                                result = AudioDisplay.audioStr.length;
                }

                return result;
        }

        inline function isInvalidKeyState() {
                var disp = optionsDisplay.controlsDisplay;
                return optionsDisplay != null && ((disp.binding || disp.bindingMania) && !disp.closed && !optionsDisplay.closed);
        }

        function down(isDown:Bool, param:Int) {
                if (!isDown || isInvalidKeyState())
                        return;
                optionsNav.scroll(1);
                var optionssLen = getOptionCountofState();
                optionsNav.resetIfOver(optionssLen);
                Main.current.playScrollSound();
        }

        function up(isDown:Bool, param:Int) {
                if (!isDown || isInvalidKeyState())
                        return;
                optionsNav.scroll(-1);
                var optionssLen = getOptionCountofState();
                optionsNav.resetIfUnder(optionssLen - 1);
                Main.current.playScrollSound();
        }

        function left(isDown:Bool, param:Int) {
                if (!isDown || isInvalidKeyState())
                        return;
                if (!ctrlHeld)
                        return;
                if (shiftHeld && (cast categoryNav.value() : OptionsCategorySelection) == GAMEPLAY)
                        return;
                switchCategory(-1);
        }

        function right(isDown:Bool, param:Int) {
                if (!isDown || isInvalidKeyState())
                        return;
                if (!ctrlHeld)
                        return;
                if (shiftHeld && (cast categoryNav.value() : OptionsCategorySelection) == GAMEPLAY)
                        return;
                switchCategory(1);
        }

        /**
                Switches to the next (dir = 1) / previous (dir = -1) options
                category — wrapping around at both ends (last → first and
                first → last) — and resets the option cursor. Used by TAB /
                SHIFT+TAB (the top-right "tab" hint and its click area) and
                the legacy CTRL+LEFT/RIGHT binds.
        **/
        function switchCategory(dir:Int) {
                optionsNav.setTo(0);
                categoryNav.scroll(dir);
                if (dir > 0)
                        categoryNav.resetIfOver(CATEGORY_COUNT);
                else
                        categoryNav.resetIfUnder(3);
                optionsDisplay.reload(cast categoryNav.value());
                Main.current.playScrollSound();
        }

        function enter(isDown:Bool, param:Int) {
                if (!isDown || isInvalidKeyState())
                        return;
                optionsDisplay.enter();
        }

        // --- Routed input (MenuInput) ---

        public override function onKeyDown(keyCode:KeyCode, keyModifier:KeyModifier):Bool {
                if (!active)
                        return false;

                if (keyCode == KeyCode.LEFT_SHIFT || keyCode == KeyCode.RIGHT_SHIFT)
                        shiftHeld = true;

                if (keyCode == KeyCode.LEFT_CTRL || keyCode == KeyCode.RIGHT_CTRL)
                        ctrlHeld = true;

                if (optionsDisplay.closed)
                        return false;

                // TAB switches categories (see the top-right "tab" hint).
                // While a keybinding listen is active on the controls display,
                // TAB stays owned by it (it exits mania binding / is ignored
                // mid-listen).
                if (keyCode == KeyCode.TAB) {
                        var cd = optionsDisplay.controlsDisplay;
                        if (cd == null || cd.closed || (!cd.binding && !cd.bindingMania)) {
                                switchCategory(shiftHeld ? -1 : 1);
                                return true;
                        }
                }

                var disp = optionsDisplay.controlsDisplay;
                if (disp != null && !disp.closed) {
                        disp.onKeyDown(keyCode, keyModifier);
                        return true;
                }

                var gfx = optionsDisplay.graphicsDisplay;
                if (gfx != null && !gfx.closed) {
                        gfx.onKeyDown(keyCode, keyModifier);
                        return true;
                }
                return false;
        }

        public override function onKeyUp(keyCode:KeyCode, keyModifier:KeyModifier):Bool {
                if (!active)
                        return false;
                if (keyCode == KeyCode.LEFT_SHIFT || keyCode == KeyCode.RIGHT_SHIFT)
                        shiftHeld = false;
                if (keyCode == KeyCode.LEFT_CTRL || keyCode == KeyCode.RIGHT_CTRL)
                        ctrlHeld = false;
                return false;
        }

        public override function onMouseDown(x:Float, y:Float, button:MouseButton):Bool {
                if (!active)
                        return false;

                // The invisible, padded click area around the top-right "tab"
                // hint does what the TAB key does: LEFT switches to the next
                // category and RIGHT switches back to the previous one, both
                // wrapping around at the ends (last → first / first → last)
                // just like TAB / SHIFT+TAB always did. It is checked before
                // routing to the category displays — the scrollable lists
                // consume every left click for dragging, and the controls
                // category treats right clicks as close — and carries the
                // same ownership guard as the TAB key: while a keybinding
                // listen or mania binding is active, the controls display
                // owns TAB instead.
                if ((button == LEFT || button == RIGHT) && !optionsDisplay.closed && tabHintSprite != null) {
                        var cd = optionsDisplay.controlsDisplay;
                        if (cd == null || cd.closed || (!cd.binding && !cd.bindingMania)) {
                                // The mouse gives window pixels; the display may be
                                // zoomed, so convert to game coordinates first.
                                var gx = (x - display.xOffset) / display.zoom;
                                var gy = (y - display.yOffset) / display.zoom;
                                var pad = TAB_HINT_CLICK_PADDING;
                                if (gx >= tabHintSprite.x - pad && gx <= tabHintSprite.x + tabHintSprite.w + pad
                                        && gy >= tabHintSprite.y - pad && gy <= tabHintSprite.y + tabHintSprite.h + pad) {
                                        switchCategory(button == RIGHT ? -1 : 1);
                                        return true;
                                }
                        }
                }

                var disp = optionsDisplay.activeDisplay;
                if (disp != null) {
                        if (disp.onMouseDown(x, y, button))
                                return true;

                        // Only the controls category falls back to the global click behavior
                        // (left = enter, right = close); the scrollable lists consume left
                        // clicks for dragging and don't react to right clicks.
                        switch ((categoryNav.value() : OptionsCategorySelection)) {
                                case CONTROLS:
                                        mousePress(x, y, button);
                                default:
                        }
                }
                return false;
        }

        public override function onMouseUp(x:Float, y:Float, button:MouseButton):Bool {
                if (!active)
                        return false;
                var disp = optionsDisplay.activeDisplay;
                if (disp != null) {
                        disp.onMouseUp(x, y, button);
                }
                return false;
        }

        public override function onMouseMove(x:Float, y:Float):Bool {
                if (!active)
                        return false;
                var disp = optionsDisplay.activeDisplay;
                if (disp != null) {
                        disp.onMouseMove(x, y);
                }
                return false;
        }

        public override function onMouseWheel(deltaX:Float, deltaY:Float, mode:MouseWheelMode):Bool {
                if (!active)
                        return false;
                if (Math.floor(deltaY) > 0) left(true, 0);
                else right(true, 0);
                return false;
        }

        function mousePress(x:Float = 0.0, y:Float = 0.0, button:MouseButton) {
                if (isInvalidKeyState())
                        return;
                if (button == LEFT)
                        enter(true, 0);
                if (button != RIGHT)
                        return;
                close();
                Main.current.playScrollSound();
        }

        override function shutDown() {
                if (optionsProg.isIn(display))
                        display.removeProgram(optionsProg);

                if (tabHintProg != null && tabHintProg.isIn(display))
                        display.removeProgram(tabHintProg);

                if (optionsDisplay != null)
                        optionsDisplay.hidePrograms();

                active = false;
        }

        override function dispose() {
                close();
                shutDown();

                optionsDisplay.dispose();

                disposed = true;
        }
}
