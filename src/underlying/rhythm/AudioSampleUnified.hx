package underlying.rhythm;

import underlying.data.AudioOutput;
import underlying.data.SaveData;
import underlying.miniaudio.MiniAudio;





@:publicFields
class AudioSampleUnified {
        static var surroundEnabled(get, never):Bool;

        inline static function get_surroundEnabled():Bool {
                return MiniAudio.isSurroundEnabled();
        }

        static var output(get, set):AudioOutput;

        inline static function get_output():AudioOutput {
                return SaveData.state.audio.output;
        }

        inline static function set_output(value:AudioOutput):AudioOutput {
                applyOutput(value);
                return value;
        }

        static function onSongLoaded(trackCount:Int):Void {
                for (i in 0...trackCount)
                        MiniAudio.setStreamChannel(i, (i == 0) ? AudioChannelIdentifier.BACKGROUND : AudioChannelIdentifier.CENTER);

                MiniAudio.setSurroundEnabled(SaveData.state.audio.output == AudioOutput.SURROUND71);
        }

        static function setTrackChannel(track:Int, channel:AudioChannelIdentifier):Void {
                MiniAudio.setStreamChannel(track, channel);
        }

        static function getTrackChannel(track:Int):AudioChannelIdentifier {
                return MiniAudio.getStreamChannel(track);
        }

        static function applyOutput(value:AudioOutput):Void {
                SaveData.state.audio.output = value;
                SaveData.save();
                MiniAudio.setSurroundEnabled(value == AudioOutput.SURROUND71);
        }
}

enum abstract AudioChannelIdentifier(Int) from Int to Int {
        var CENTER = 0;
        var BACKGROUND = 1;
        var SUB = 2;
}
