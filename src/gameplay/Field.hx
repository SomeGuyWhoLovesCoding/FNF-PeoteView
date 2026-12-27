package gameplay;

import lime.media.AudioBuffer;
import lime.media.AudioSource;
import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import lime.ui.MouseButton;

/**
	The field of the gameplay state.
	This is an internal structure and should only be used inside of the playfield NOT to be touched with.
	It is responsible for managing the actors in the game, such as the player, opponent, and spectator.
	It also handles the game over logic and camera movement.
	@since Development
**/
@:publicFields
class Field {
	var actors:Array<Actor>;

	var spectator(get, set):Actor;

	inline function get_spectator() {
		return actors[0];
	}

	inline function set_spectator(actor:Actor) {
		return actors[0] = actor;
	}

	var opponent(get, set):Actor;

	inline function get_opponent() {
		return actors[1];
	}

	inline function set_opponent(actor:Actor) {
		return actors[1] = actor;
	}

	var player(get, set):Actor;

	inline function get_player() {
		return actors[2];
	}

	inline function set_player(actor:Actor) {
		return actors[2] = actor;
	}

	var numSpectators:Int = 1;
	var parent:PlayField;

	static var singPoses:Array<String> = ["singLEFT", "singDOWN", "singUP", "singRIGHT"];
	static var missPoses:Array<String> = ["singLEFTmiss", "singDOWNmiss", "singUPmiss", "singRIGHTmiss"];

	// The character trio every song uses. Single source of truth — the
	// editor HUD (HealthBar.actorDataAt) mirrors these names so the
	// editor's health icons/palette match gameplay by construction.
	static var SPECTATOR_NAME:String = "gf";
	static var OPPONENT_NAME:String = "dad";
	static var PLAYER_NAME:String = "bfSgwlfnf";

	function new(parent:PlayField) {
		this.parent = parent;

		actors = [];
		actors.resize(3);

		spectator = Actor.create(parent.view, "spectator", SPECTATOR_NAME, 250, -100, 24, true);
		spectator.mirror = !spectator.mirror;
		spectator.playAnimation("danceLeft");
		spectator.addToBuffer();

		opponent = Actor.create(parent.view, "opponent", OPPONENT_NAME, 250, -100, 24, true);
		opponent.mirror = !opponent.mirror;
		opponent.preComputeSingPosesOfAnimations(singPoses);
		opponent.preComputeMissPosesOfAnimations(missPoses);
		opponent.playAnimation("idle");
		opponent.startingShakeFrame = 0;
		opponent.endingShakeFrame = 1;
		opponent.finishAnim = "idle";
		opponent.addToBuffer();

		player = Actor.create(parent.view, "player", PLAYER_NAME, 625, 250, 24, true);
		player.preComputeSingPosesOfAnimations(singPoses);
		player.preComputeMissPosesOfAnimations(missPoses);
		player.playAnimation("idle");
		player.startingShakeFrame = 0;
		player.endingShakeFrame = 1;
		player.finishAnim = "idle";
		player.addToBuffer();

		Main.conductor.onStep.add(stepHit);
		Main.conductor.onBeat.add(beatHit);

		scrollCamera.y = -100;
		targetCamera.x = 0;
		targetCamera.y = 0;
	}

	function stepHit(step:Float) {
		if (isInGameOver)
			return;
		for (actor in actors) {
			if (actor.singAnimationRunning) {
				// actor.singStepElapsed++;
				// ok yea this is it
				// this is how psych did its sustain note play
				//
				if (actor.shake)
					actor.singDurationElapsed = 0;
			}
		}
	}

	function beatHit(beat:Float) {
		if (isInGameOver) {
			if (beat > 0) {
				actorOnGameOver.playAnimation("deathLoop");
			}
			return;
		}

		var beatIsEven = beat % 2 == 0;
		for (actor in actors) {
			if (actor == spectator)
				continue;
			if (!actor.animationRunning && beatIsEven)
				actor.playAnimation("idle");
		}
		spectator.playAnimation(beatIsEven ? "danceLeft" : "danceRight");
	}

	var targetCamera:Vec2 = {x: 0, y: 0};
	var scrollCamera:Vec2 = {x: 0, y: 0};

	inline function updateCamera(deltaTime:Float) {
		var ratio = Math.min(deltaTime * 0.01, 1.0);
		var view = parent.view;

		var shake = parent.viewShake;
		var additiveShake = parent.additiveViewShake;

		scrollCamera.x = Tools.lerp(scrollCamera.x, targetCamera.x, ratio);
		scrollCamera.y = Tools.lerp(scrollCamera.y, targetCamera.y, ratio);
		view.scroll.x = scrollCamera.x;
		view.scroll.y = scrollCamera.y;
		view.shake(shake.x + additiveShake.x, shake.y + additiveShake.y);
	}

	function update(deltaTime:Float) {
		for (actor in actors) {
			if (isInGameOver) {
				if (actor != actorOnGameOver) {
					var ratio = (deltaTime * 0.001);
					actor.color.aF = Math.max(actor.color.aF - ratio, 0);
					actor.color.luminanceF = Math.max(actor.color.luminanceF - ratio, 0);
				}
			}
			actor.update(deltaTime);
		}

		var check = !isInGameOver && parent.died;
		check = parent.died;
		if (isInGameOver) {
			updateGameOver(deltaTime);
		} else if (check) {
			gameOver();
		}
	}

	function render() {
		for (actor in actors) {
			actor.render();
		}
	}

	function resetCharacters() {
		spectator.shake = false;
		spectator.playAnimation("danceLeft");

		opponent.shake = false;
		opponent.playAnimation("idle");

		player.shake = false;
		player.playAnimation("idle");
	}

	function sing(index:Int, char:Actor, miss:Bool = false, shake:Bool = false, skipAnimation:Bool = false) {
		char.shake = shake;
		if (skipAnimation)
			return;
		if (miss) {
			char.playAnimationFromMissId(index);
			return;
		}
		char.playAnimationFromSingId(index);
	}

	var turnoncustomcamera = false;

	var defaultCameraXpos:Array<Float> = [-50, 50];
	var defaultCameraYpos:Array<Float> = [0, 0];

	inline function charFromNoteLane(lane:Int) {
		return (lane == 0 ? opponent : player);
	}

	inline function hitNote(note:MetaNote, timing:Float) {
		// note.duration is in seconds; the 80 ms sustain threshold is in ms.
		sing(note.index, (note.lane == 0 ? opponent : player), false, note.duration * MetaNote.MS_PER_SECOND > 80 && timing < parent.hitbox * 0.5);

		// defaults to when you want to implement your own custom camera logic
		// whether you want to replicate the logic of vanilla's or if you just want some mid-song cutscene camera
		if (turnoncustomcamera)
			return;

		targetCamera.x = defaultCameraXpos[note.lane];
		targetCamera.y = defaultCameraYpos[note.lane];
	}

	inline function missNote(note:MetaNote) {
		var char = charFromNoteLane(note.lane);
		sing(note.index, char, true, false);
	}

	inline function completeSustain(note:MetaNote) {
		var char = charFromNoteLane(note.lane);
		// char.singAnimationFinished = true;
		sing(note.index, char, false, false, true);
	}

	inline function releaseSustain(note:MetaNote) {
		var char = charFromNoteLane(note.lane);
		sing(note.index, char, true, false);
	}

	function dispose() {
		for (actor in actors)
			actor.dispose();

		parent.view.scroll.x = parent.view.scroll.y = 0;
		parent.view.fov = 1.0;

		Main.conductor.onStep.remove(stepHit);
		Main.conductor.onBeat.remove(beatHit);

		// Death audio: a game-over still running when the playfield
		// tears down (endGameOver's delayed switchState, or a mid-death
		// state switch) must not leak its loop/sfx into the next state.
		// Invalidation happens BEFORE the stop calls: a pending
		// haxe.Timer from endGameOver firing after dispose would
		// otherwise restart state on a dead Field.
		_gameover_end_call = null;
		Main.current.mouseDown = null;
		if (gameOverMusic >= 0) {
			MiniAudio.stopBackgroundTrack(gameOverMusic);
			gameOverMusic = -1;
		}
		if (gameOverSound >= 0) {
			MiniAudio.stopSoundEffect(gameOverSound);
			gameOverSound = -1;
		}
		if (gameOverConfirm >= 0) {
			MiniAudio.stopSoundEffect(gameOverConfirm);
			gameOverConfirm = -1;
		}
		isInGameOver = false;
	}

	// GAME OVER IMPL
	var isInGameOver:Bool;
	var gameOverSound:Int = -1;
	var gameOverMusic:Int = -1;
	var gameOverConfirm:Int = -1;
	var actorOnGameOver:Actor;
	var gameOverConfirmed:Bool;

	function gameOver() {
		_gameover_end_call = (x:Float, y:Float, button:MouseButton) -> {
			endGameOver(button == MouseButton.RIGHT);
		};

		var gameOverMeta = Chart.header.gameOver;
		var theme = gameOverMeta.theme;
		var bpm = gameOverMeta.bpm;

		//BOTTLENECK: low [synchronous main-thread disk load + decode of 3 death audio assets mid-gameplay] | FIX: [preload death music/sfx/confirm at song load]
		gameOverMusic = MiniAudio.loadBackgroundTrack('assets/death/fnf_loss_music-${theme}.ogg');

		gameOverSound = MiniAudio.loadSoundEffect('assets/death/fnf_loss_sfx-${theme}.ogg');
		MiniAudio.playSoundEffect(gameOverSound, 0.7);

		gameOverConfirm = MiniAudio.loadSoundEffect('assets/death/fnf_loss_end-${theme}.ogg');

		Main.conductor.reset();
		Main.conductor.changeBpmAt(0, bpm);

		actorOnGameOver.playAnimation("firstDeath");
		actorOnGameOver.finishAnim = "deathLoop";
		actorOnGameOver.shake = false;

		actorOnGameOver.finishCallback = () -> {
			MiniAudio.playBackgroundTrack(gameOverMusic);
			MiniAudio.setBackgroundTrackVolume(gameOverMusic, 0.7);
			MiniAudio.setBackgroundTrackLooping(gameOverMusic, true);
		}

		isInGameOver = true;
	}

	function endGameOver(goBack:Bool = false) {
		MiniAudio.stopBackgroundTrack(gameOverMusic);

		if (goBack) {
			isInGameOver = false;
			// Back to the menu this song session was started from
			// (main menu normally, editor menu for editor-flow picks).
			Main.switchState(Main.songExitState);
			return;
		}

		var gameOverMeta = Chart.header.gameOver;
		var theme = gameOverMeta.theme;

		MiniAudio.playSoundEffect(gameOverConfirm, 0.7);

		actorOnGameOver.finishAnim = "";
		actorOnGameOver.playAnimation("deathConfirm");

		Main.current.controls.unBind();
		parent.inputSystem.removeEvents();
		gameOverConfirmed = true;

		haxe.Timer.delay(() -> {
			// A state switch (or another death) may have torn the
			// playfield down while this timer was pending — dispose()
			// cleared the end call and the audio handles; nothing left
			// to do on a dead Field.
			if (parent.disposed || gameOverConfirm < 0)
				return;

			MiniAudio.stopSoundEffect(gameOverConfirm);
			gameOverConfirm = -1;
			isInGameOver = gameOverConfirmed = false;
			Main.switchState(GAMEPLAY);
			parent.display.show();
		}, 6000);
	}

	function updateGameOver(deltaTime:Float) {
		Main.current.mouseDown = gameOverConfirmed ? null : _gameover_end_call;

		if (MiniAudio.isBackgroundTrackPlaying(gameOverMusic)) {
			Main.conductor.time += deltaTime;
		}
	}

	// to fix the stupid shit that can't be fixed anywhere else
	var _gameover_end_call:(Float, Float, MouseButton) -> Void;
}
