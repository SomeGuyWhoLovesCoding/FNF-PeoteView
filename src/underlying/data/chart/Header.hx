package underlying.data.chart;

@:publicFields
@:structInit
class Header {
	@:optional var dir:String;

	var title:String;

	var artist:String;

	var genres:Array<Genre>;

	var speed:Float;

	var bpm:Float;

	var timeSig:Array<Int>;

	var stage:String;

	var instDir:String;

	var voicesDirs:Array<String>;

	var mania:Int;

	var difficulty:Difficulty;

	var gameOver:GameOverMeta;

	var actors:Array<ActorMeta>;

	function toString() {
		return
			'{ title => $title, artist => $artist, genres => $genres, speed => $speed, bpm => $bpm, timeSig => $timeSig, stage => $stage, instDir => $instDir, voicesDirs => $voicesDirs, mania => $mania, difficulty => $difficulty, gameOver => ${gameOver.toString()}, actors => ${[for (actor in actors) actor.toString()   ]} }';
	}
}
