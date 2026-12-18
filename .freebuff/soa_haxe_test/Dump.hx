import underlying.data.chart.MetaNote;
import underlying.rhythm.NoteSOAComponent;
import haxe.io.FPHelper;
import haxe.Int64;
import sys.io.File;
import sys.io.FileOutput;

@:access(underlying.rhythm.NoteSOAComponent)
class Dump {
	static function writeOut(fo:FileOutput, out:Array<Float>):Void {
		var n = out.length;
		fo.writeByte(n & 0xFF);
		fo.writeByte((n >>> 8) & 0xFF);
		fo.writeByte((n >>> 16) & 0xFF);
		fo.writeByte((n >>> 24) & 0xFF);
		for (v in out) {
			var b = FPHelper.doubleToI64(v);
			fo.writeByte(b.low & 0xFF);
			fo.writeByte((b.low >>> 8) & 0xFF);
			fo.writeByte((b.low >>> 16) & 0xFF);
			fo.writeByte((b.low >>> 24) & 0xFF);
			fo.writeByte(b.high & 0xFF);
			fo.writeByte((b.high >>> 8) & 0xFF);
			fo.writeByte((b.high >>> 16) & 0xFF);
			fo.writeByte((b.high >>> 24) & 0xFF);
		}
	}
	static function main() {
		var fo = File.write("haxe_dump.bin", true);
		var longRun = [];
		for (i in 0...40) {
			var d = (i == 20 || i == 37) ? 0.25 : 0.0;
			longRun.push(new MetaNote(i * 0.5, d, 0, 0, 0));
		}
		writeOut(fo, NoteSOAComponent.encodeNotes(longRun, true));
		var multi = [];
		for (i in 0...300) {
			var d = (i == 7 || i == 130 || i == 299) ? 0.75 : 0.0;
			multi.push(new MetaNote(5.0 + i * 0.5, d, 0, 0, 0));
		}
		writeOut(fo, NoteSOAComponent.encodeNotes(multi, true));
		var inl = [];
		for (i in 0...8) inl.push(new MetaNote(0.0, i == 1 ? 0.25 : 0.0, 1, 1, 1));
		for (i in 0...8) inl.push(new MetaNote(0.0, 0.0, 2, 2, 2));
		for (i in 0...8) inl.push(new MetaNote(1.0, 0.0, 2, 2, 2));
		for (i in 0...8) inl.push(new MetaNote(1.0, i == 4 ? 0.5 : 0.0, 1, 1, 1));
		writeOut(fo, NoteSOAComponent.encodeNotes(inl, true));
		var weird = [];
		var pat = [-3.141592653589793, 1e-300, -0.0, 0.0, 2.718281828459045, -1e300, 12345.678901234567, 1.0000000000000002];
		for (i in 0...64) weird.push(new MetaNote(pat[i % 8], i % 11 == 0 ? 1e-300 : 0.0, 0, 0, 0));
		writeOut(fo, NoteSOAComponent.encodeNotes(weird, true));
		fo.close();
		Sys.println("HAXE_DUMP_OK");
	}
}
