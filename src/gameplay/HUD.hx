package gameplay;

import lime.ui.KeyCode;
import lime.ui.KeyModifier;

/**
	The playfield's HUD.
	This is an internal structure and should only be used inside of the playfield NOT to be touched with.
	It is used to display the player's health, score, time bar, and rating popup.
	It is responsible for rendering the HUD and updating it based on the player's input and game state.
	@since Development
**/
@:publicFields
class HUD {
	static var uiBuf(default, null):Buffer<UISprite>;
	static var uiProg(default, null):CustomProgram;

	static var scoreTxt(default, null):Text;
	static var watermarkTxt(default, null):Text;
	static var timeBarTxt(default, null):Text;

	var ratingPopup(default, null):UISprite;
	var comboNumbers(default, null):Array<UISprite> = [];

	var healthBar(default, null):HealthBar;

	var timeBarParts(default, null):Array<UISprite> = [];
	var timeBarBG(default, null):UISprite;

	var timeBarWS(default, null):Float;
	var timeBarHS(default, null):Float;
	var timeBarXA(default, null):Float;
	var timeBarYA(default, null):Float;

	/** Last rendered score line; rebuilt only when score/misses/accuracy change. */
	var lastScoreText:String = null;
	var lastScore:Int64 = 0;
	var lastMisses:Int64 = 0;
	var lastAccEarned:Int64 = 0;
	var lastAccTotal:Int64 = 0;

	/** Last formatted time-bar string; rebuilt only when the displayed second changes. */
	var lastTimeText:String = null;
	var lastTimeSecond:Int = -1;

	/** Last combo string; rebuilt only when the combo changes. */
	var lastComboNum:Int64 = 0;
	var comboNumStr:String = "0";

	var display(default, null):CustomDisplay;
	var parent(default, null):PlayField;

	/**
		Create the playfield UI.
	**/
	function new(display:CustomDisplay, parent:PlayField) {
		this.display = display;
		this.parent = parent;

		display.addProgram(uiProg);

		timeBarWS = UISprite.timeBarProperties[2];
		timeBarHS = UISprite.timeBarProperties[3];

		timeBarXA = UISprite.timeBarProperties[4];
		timeBarYA = UISprite.timeBarProperties[5];

		// HEALTH BAR SETUP

		HealthBar.init(display);
		healthBar = new HealthBar(display, parent);

		// TIME BAR SETUP

		timeBarBG = new UISprite();
		timeBarBG.type = TIME_BAR;
		timeBarBG.changeID(0);
		timeBarBG.x = (Main.INITIAL_WIDTH - timeBarBG.w) * 0.5;
		timeBarBG.y = Main.INITIAL_HEIGHT - 24;

		// TIME BAR PART SETUP

		for (i in 0...2) {
			var part = timeBarParts[i] = new UISprite();
			part.w = timeBarBG.w - (timeBarWS * 2.0);
			part.h = timeBarBG.h - timeBarHS;
			part.x = timeBarBG.x + timeBarXA;
			part.y = timeBarBG.y + timeBarYA;
			part.plainColor = 1.0;
			part.c = i == 0 ? 0x000000FF : 0xFFFFFFFF;

			uiBuf.addElement(part);
		}

		uiBuf.addElement(timeBarBG);

		updateTimeBarParts();

		// TEXT SETUP

		if (watermarkTxt == null) {
			watermarkTxt = new Text("watermarkTxtPF", 0, 0, display, 'FV v${MainMenu.fnfpVer}');
			watermarkTxt.outlineColor = 0x000000FF;
			watermarkTxt.outlineSize = 1;
		}
		// The watermark doubles as the editor's help hint: the version
		// string did nothing useful there, so editor mode points at the
		// instructions card instead (F1 opens it, a background triple
		// click/tap too — see PlayFieldEditorMode). The hint is a long
		// string, so it runs at half scale in the TOP-LEFT — the bottom
		// row it used to share with "FV v..." is occupied by the centered
		// time bar, which the long text would run into. Gameplay keeps
		// the version watermark bottom-left at full size. set_text skips
		// relayout when unchanged, and the HUD is rebuilt on every mode
		// switch (the toggle restarts the song state), so the two modes
		// can share the static text.
		if (parent.playfieldEditorMode) {
			watermarkTxt.text = "Press F1 or triple click/tap for editor's input instructions";
			watermarkTxt.scale = 0.5;
			watermarkTxt.x = 0;
			watermarkTxt.y = 2;
		} else {
			watermarkTxt.text = 'FV v${MainMenu.fnfpVer}';
			watermarkTxt.scale = 1;
			watermarkTxt.x = 0;
			watermarkTxt.y = Main.INITIAL_HEIGHT - watermarkTxt.height;
		}
		watermarkTxt.addProgram();

		if (timeBarTxt == null) {
			timeBarTxt = new Text("timeBarTxt", 0, 0, display, Tools.formatTime(Mixer.length - Math.max(parent.songPosition, 0)));
			timeBarTxt.x = (Main.INITIAL_WIDTH - timeBarTxt.width) * 0.5;
			timeBarTxt.y = timeBarBG.y - 2;
			timeBarTxt.scale = 1.15;
			timeBarTxt.outlineColor = 0x000000FF;
			timeBarTxt.outlineSize = 2;
		}
		timeBarTxt.addProgram();

		updateTimeBarText();

		if (scoreTxt == null) {
			scoreTxt = new Text("scoreTxt", 0, 0, display, "", "inconsolata");
			scoreTxt.outlineColor = 0x000000FF;
			scoreTxt.outlineSize = 1.25;
		}
		scoreTxt.addProgram();
		/*scoreTxt.color = 0xFFDC8CFF;
			scoreTxt.setMarkerPairs([new TextFormatMarkerPair('#1#', Color.WHITE, Color.RED),
				new TextFormatMarkerPair('#2#', Color.GREEN, Color.BLUE),
				new TextFormatMarkerPair('#3#', Color.BLACK, Color.PURPLE)]); */

		updateScoreText(0.0);

		// RATING AND COMBO NUMBER POPUP SETUP
		ratingPopup = new UISprite();
		ratingPopup.type = RATING_POPUP;
		ratingPopup.changeID(0);
		ratingPopup.x = 500;
		ratingPopup.y = 360;
		ratingPopup.alpha = 0.0;
		uiBuf.addElement(ratingPopup);

		for (i in 0...3)
			addComboNumber();

		setHUDAlpha(0.0);
	}

	/**
		Initializes the HUD with a static buffer and program.
	**/
	static function init() {
		if (uiBuf == null) {
			uiBuf = new Buffer<UISprite>(16, 16);
			uiProg = new CustomProgram(uiBuf);

			var tex = TextureSystem.getTexture("uiTex");
			UISprite.init(uiProg, "uiTex", tex);
		}
	}

	var alphaLerp:Float = .0;

	/**
		Updates the HUD.
	**/
	function update(deltaTime:Float) {
		if (SaveData.state.preferences.ratingPopup) {
			updateRatingPopup(deltaTime);
		}
		healthBar.update(deltaTime);
		updateScoreText(deltaTime);

		var t = Math.min(deltaTime * 0.015, 1.0);

		if (parent.songStarted && alphaLerp != 1.0) {
			alphaLerp = Tools.lerp(alphaLerp, 1.0, t);
			setHUDAlpha(alphaLerp);
		}
	}

	/**
		Renders the HUD.
	**/
	function render() {
		if (SaveData.state.preferences.ratingPopup) {
			updateComboNumbers();
		}
		updateTimeBarParts();
		updateTimeBarText();
	}

	/**
		Individualized function to make it possible to change the score text even after render has happened.
	**/
	function updateBuffers() {
		HealthBar.hbBuf.update();
		uiBuf.update();
	}

	/**
		Sets the entire hud's alpha. The watermark text won't be affected.
	**/
	function setHUDAlpha(alpha:Float) {
		healthBar.bg.alpha = alpha;

		for (part in healthBar.parts) {
			part.alpha = alpha;
		}

		for (icon in healthBar.healthIcons) {
			icon.alpha = alpha;
		}

		timeBarBG.alpha = alpha;

		for (part in timeBarParts) {
			part.alpha = alpha;
		}

		timeBarTxt.alpha = alpha;
		scoreTxt.alpha = alpha;
	}

	/**
		Updates the rating popup.
	**/
	function updateRatingPopup(deltaTime:Float) {
		if (parent.disposed || parent.died)
			return;

		if (ratingPopup == null)
			return;

		ratingPopup.alpha = Tools.fixElementAlphaFromFadingLerp(Tools.lerp(ratingPopup.alpha, 0.0, Math.min(deltaTime * 0.005, 1.0)));
		ratingPopup.y = Tools.lerp(ratingPopup.y, 320, Math.min(deltaTime * 0.0125, 1.0));

		//BOTTLENECK: low [per-frame uiBuf.updateElement even when rating popup is fully faded] | FIX: [skip updateElement while alpha is 0]
		uiBuf.updateElement(ratingPopup);
	}

	/**
		Updates the combo numbers.
	**/
	function updateComboNumbers() {
		if (parent.disposed || parent.died)
			return;

		if (parent.combo != lastComboNum) {
			lastComboNum = parent.combo;
			comboNumStr = Int64.toStr(parent.combo);
		}
		var numStr = comboNumStr;

		var comboNumberStrLen = numStr.length;

		if (comboNumberStrLen <= 3)
			comboNumberStrLen = 3;

		while (comboNumbers.length < comboNumberStrLen)
			addComboNumber();

		while (comboNumbers.length > comboNumberStrLen) {
			var comboNumber = comboNumbers.pop();
			uiBuf.removeElement(comboNumber);
		}

		for (i in 0...comboNumbers.length) {
			var comboNumber = comboNumbers[i];

			if (comboNumber == null)
				continue;

			var digit = numStr.charCodeAt(i <= numStr.length ? (numStr.length - 1) - i : numStr.length - 1) - 48;

			comboNumber.y = ratingPopup.y + (ratingPopup.h + 5);
			comboNumber.alpha = ratingPopup.alpha;

			if (i > 2) {
				if (i >= numStr.length) {
					comboNumber.alpha = 0;
				}
			}

			if (comboNumber.curID != digit)
				comboNumber.changeID(i >= numStr.length ? 0 : digit);

			uiBuf.updateElement(comboNumber);
		}
	}

	/**
		Adds a new combo number onto the ui buffer.
	**/
	function addComboNumber() {
		// COMBO NUMBERS SETUP
		var comboNumber = new UISprite();
		comboNumber.type = COMBO_NUMBER;
		comboNumber.changeID(0);
		comboNumber.x = ratingPopup.x + 208 - ((comboNumber.w + 2) * comboNumbers.length);
		comboNumber.y = ratingPopup.y + (ratingPopup.h + 5);
		comboNumber.alpha = 0.0;
		comboNumbers.push(comboNumber);
		uiBuf.addElement(comboNumber);
	}

	/**
		Updates the score text.
	**/
	function updateScoreText(deltaTime:Float) {
		//BOTTLENECK: mid [per-frame string interpolation + accuracy.toString() allocation every frame] | FIX: [cache last score/misses/accuracy and rebuild string only when any changes]
		// Compare the Int64 counters directly: reading accuracy.left/right
		// builds an Int128 object, which made this per-frame check allocate.
		if (lastScoreText == null || parent.score != lastScore || parent.misses != lastMisses
			|| parent.accuracy.earned != lastAccEarned || parent.accuracy.total != lastAccTotal) {
			lastScore = parent.score;
			lastMisses = parent.misses;
			lastAccEarned = parent.accuracy.earned;
			lastAccTotal = parent.accuracy.total;
			lastScoreText = 'Score: ${parent.score} | Misses: ${parent.misses} | Accuracy: ${parent.accuracy.toString()}';
		}
		// The editor replaces this line with its own readout right after
		// hud.update, so writing the score string here would relayout and
		// upload the text twice every frame (the readout write wins anyway).
		if (parent.editorMode == null && scoreTxt.text != lastScoreText)
			scoreTxt.text = lastScoreText;
		scoreTxt.scale = Tools.lerp(scoreTxt.scale, 1.0, Math.min(deltaTime * 0.02, 1.0));
		scoreTxt.x = healthBar.bg.x + ((healthBar.bg.w - scoreTxt.width) * 0.5);
		scoreTxt.y = healthBar.bg.y + (healthBar.bg.h + 6);
	}

	/**
		Updates the timebar text.
	**/
	function updateTimeBarParts() {
		if (parent.disposed || parent.died)
			return;

		var part = timeBarParts[1];

		if (part == null)
			return;

		part.w = (timeBarBG.w - (timeBarWS * 2.0)) * (parent.songPosition / Mixer.length);
		part.x = timeBarBG.x + timeBarXA;
		part.y = timeBarBG.y + timeBarYA;

		if (part.w < 0)
			part.w = 0;

		uiBuf.updateElement(part);
	}

	/**
		Updates the timebar text.
	**/
	function updateTimeBarText() {
		var timeLeft = Mixer.length - Math.max(parent.songPosition, 0);
		if (Std.int(timeLeft) != lastTimeSecond) {
			lastTimeSecond = Std.int(timeLeft);
			lastTimeText = Tools.formatTime(timeLeft);
		}
		if (timeBarTxt.text != lastTimeText)
			timeBarTxt.text = lastTimeText;
		timeBarTxt.x = (Main.INITIAL_WIDTH - timeBarTxt.width) * 0.5;
		timeBarTxt.y = timeBarBG.y - 2;
	}

	/**
		Hides the rating popup.
	**/
	function hideRatingPopup() {
		if (parent.disposed || parent.died)
			return;

		ratingPopup.alpha = 0.0;
		uiBuf.updateElement(ratingPopup);
	}

	/**
		Wakes up the rating popup.
	**/
	function respondWithRatingID(id:Int) {
		if (parent.disposed || parent.died)
			return;

		ratingPopup.alpha = 1.0;
		ratingPopup.y = 300;
		ratingPopup.changeID(id);
		uiBuf.updateElement(ratingPopup);
	}

	/**
		Dispose the hud.
	**/
	function dispose() {
		uiBuf.removeElement(ratingPopup);
		ratingPopup = null;

		while (comboNumbers.length != 0) {
			var comboNumber = comboNumbers.pop();
			uiBuf.removeElement(comboNumber);
		}
		comboNumbers = null;

		if (healthBar != null) {
			healthBar.dispose();
			healthBar = null;
		}

		uiBuf.removeElement(timeBarBG);
		timeBarBG = null;

		while (timeBarParts.length != 0) {
			var timeBarPart = timeBarParts.pop();
			uiBuf.removeElement(timeBarPart);
		}
		timeBarParts = null;

		watermarkTxt.removeProgram();
		timeBarTxt.removeProgram();
		scoreTxt.removeProgram();

		display.removeProgram(uiProg);
	}
}
