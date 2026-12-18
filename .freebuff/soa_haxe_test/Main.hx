import underlying.data.chart.MetaNote;
import underlying.rhythm.NoteSOAComponent;
import haxe.io.FPHelper;
import haxe.Int64;

@:access(underlying.rhythm.NoteSOAComponent)
class Main {
	static function bits(v:Float):Int64 return FPHelper.doubleToI64(v);
	static function same(a:Float, b:Float):Bool return bits(a) == bits(b);
	static function fail(msg:String):Void {
		Sys.println("FAIL: " + msg);
		Sys.exit(1);
	}
	static function check(cond:Bool, msg:String):Void {
		if (!cond) fail(msg);
	}
	static function countRangeBlocks(out:Array<Float>):Int {
		var i = 0;
		var n = 0;
		while (i < out.length) {
			var b = bits(out[i]);
			if ((b & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE) {
				++n;
				var slots = ((b.low >>> 8) & 0xFF) | (((b.low >>> 24) & 0xFF) << 8);
				i += 1 + slots;
			} else {
				++i;
			}
		}
		return n;
	}

	static function main() {
		var notes = [
			new MetaNote(0.0, 0.0, 1, 1, 1),
			new MetaNote(1.0, 0.5, 1, 1, 1),
			new MetaNote(2.0, 0.0, 1, 1, 1),
			new MetaNote(3.0, 0.0, 1, 1, 1),
			new MetaNote(4.0, 0.25, 2, 1, 1),
			new MetaNote(5.0, 0.0, 2, 1, 1),
			new MetaNote(6.0, 0.0, 2, 2, 1)
		];
		var out = NoteSOAComponent.encodeNotes(notes, true);
		check(out.length == 14, "example length " + out.length);
		check(bits(out[0]) == (NoteSOAComponent.TAG_LANE | Int64.ofInt(1)), "lane inc");
		check(bits(out[1]) == (NoteSOAComponent.TAG_TYPE | Int64.ofInt(1)), "type inc");
		check(bits(out[2]) == (NoteSOAComponent.TAG_INDEX | (Int64.make(2, 0)) | Int64.ofInt(1)), "index inc mask 2");
		check(same(out[3], 0.0), "pos 0 raw");
		check(same(out[4], 1.0), "pos 1 raw");
		check(same(out[5], 0.5), "dur 0.5 raw");
		check(same(out[6], 2.0), "pos 2 raw");
		check(same(out[7], 3.0), "pos 3 raw");
		check(bits(out[8]) == (NoteSOAComponent.TAG_INDEX | (Int64.make(1, 0)) | Int64.ofInt(1)), "index inc mask 1");
		check(same(out[9], 4.0), "pos 4 raw");
		check(same(out[10], 0.25), "dur 0.25 raw");
		check(same(out[11], 5.0), "pos 5 raw");
		check(bits(out[12]) == (NoteSOAComponent.TAG_TYPE | Int64.ofInt(1)), "type inc mask 0");
		check(same(out[13], 6.0), "pos 6 raw");

		var neg = [
			new MetaNote(-0.0, 0.0, 3, 2, 1),
			new MetaNote(-3.5, 0.5, 7, 0, 0),
			new MetaNote(2.0, 0.0, 0, 0, 0),
			new MetaNote(2.0, 1.25, 0, 0, 0)
		];
		var negOut = NoteSOAComponent.encodeNotes(neg, true);
		check(negOut.length == 14, "neg length " + negOut.length);
		check(bits(negOut[0]) == NoteSOAComponent.TAG_ORDER, "neg order marker");
		check(bits(negOut[1]) == Int64.make(0x7FF90000, 1), "neg lane inc");
		check(bits(negOut[2]) == Int64.make(0x7FFA0000, 2), "neg type inc");
		check(bits(negOut[3]) == Int64.make(0x7FFB0000, 3), "neg index inc");
		check(bits(negOut[4]) == bits(-0.0), "neg zero raw bits");
		check(bits(negOut[5]) == Int64.make(0x7FF90000, -1), "second lane inc");
		check(bits(negOut[6]) == Int64.make(0x7FFA0000, -2), "second type inc");
		check(bits(negOut[7]) == (Int64.make(0x7FFB0000, 4) | Int64.make(1, 0)), "second index inc mask1");
		check(same(negOut[8], -3.5), "neg pos raw");
		check(same(negOut[9], 0.5), "neg pos duration raw");
		check(bits(negOut[10]) == (Int64.make(0x7FFB0000, -7) | Int64.make(2, 0)), "third index inc mask2");
		check(same(negOut[11], 2.0), "pos 2 raw");
		check(same(negOut[12], 2.0), "pos 2b raw");
		check(same(negOut[13], 1.25), "dur 1.25 raw");
		var negNoDur = NoteSOAComponent.encodeNotes(neg, false);
		check(negNoDur.length == 12, "neg no duration length " + negNoDur.length);

		var longRun = [];
		for (i in 0...40) {
			var d = (i == 20 || i == 37) ? 0.25 : 0.0;
			longRun.push(new MetaNote(i * 0.5, d, 0, 0, 0));
		}
		var longOut = NoteSOAComponent.encodeNotes(longRun, true);
		check(longOut.length < 44, "long run compressed length " + longOut.length);
		var lh = bits(longOut[0]);
		check((lh & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "long run range tag");
		check((lh.low & 0xFF) == 39, "long run count");
		check(((lh.low >>> 16) & 1) == 1, "long run duration flag");
		var longNoDur = NoteSOAComponent.encodeNotes(longRun, false);
		check(longNoDur.length < 40, "long nd compressed length " + longNoDur.length);
		var lnh = bits(longNoDur[0]);
		check((lnh & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "long nd range tag");
		check(((lnh.low >>> 16) & 1) == 0, "long nd duration flag");

		var ladder = [];
		for (i in 0...128) {
			var d = (i == 0 || i == 127) ? 0.375 : 0.0;
			ladder.push(new MetaNote(i * 0.25, d, 0, 0, 0));
		}
		var ladOut = NoteSOAComponent.encodeNotes(ladder, true);
		check(ladOut.length < 128, "128 ladder compressed " + ladOut.length);
		var ladh = bits(ladOut[0]);
		check((ladh & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "128 ladder range tag");
		check((ladh.low & 0xFF) == 127, "128 ladder count");
		check(((ladh.low >>> 16) & 1) == 1, "128 ladder duration flag");
		var tail = [];
		for (i in 0...129) {
			var d = (i == 0 || i == 127 || i == 128) ? 0.375 : 0.0;
			tail.push(new MetaNote(-1.0 + i * 0.125, d, 0, 0, 0));
		}
		var tailOut = NoteSOAComponent.encodeNotes(tail, true);
		check(tailOut.length < 129, "129 tail compressed " + tailOut.length);
		var tailh = bits(tailOut[0]);
		check((tailh & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "129 tail range tag");
		check((tailh.low & 0xFF) == 127, "129 tail first count");

		var wide = [
			new MetaNote(1.0, 0.0, -2147483648, 0xABCDEF, 255),
			new MetaNote(2.0, 0.0, -2147483648, 0xABCDEF, 255)
		];
		var wideOut = NoteSOAComponent.encodeNotes(wide, true);
		check(wideOut.length == 5, "wide length " + wideOut.length);
		check(bits(wideOut[0]) == Int64.make(0x7FF90000, 255), "wide lane inc");
		check(bits(wideOut[1]) == Int64.make(0x7FFA0000, 0xABCDEF), "wide type inc");
		check(bits(wideOut[2]) == Int64.make(0x7FFB0000, 0x80000000), "wide index inc");
		check(same(wideOut[3], 1.0) && same(wideOut[4], 2.0), "wide positions raw");

		var many = [];
		for (i in 0...400)
			many.push(new MetaNote(i * 0.25, (i % 19 == 0) ? 0.5 : 0.0, i % 20, 0, 0));
		var manyOut = NoteSOAComponent.encodeNotes(many, true);
		check(manyOut.length < many.length, "20-slab growth compressed " + manyOut.length);
		var sawRange = false;
		for (v in manyOut) {
			if ((bits(v) & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE) {
				sawRange = true;
				break;
			}
		}
		check(sawRange, "20-slab growth uses range blocks");
		var manyInline = [];
		for (i in 0...400)
			manyInline.push(new MetaNote(((i * 37) % 101) * 0.25, (i % 13 == 0) ? 0.25 : 0.0, i % 20, 0, 0));
		var manyInlineOut = NoteSOAComponent.encodeNotes(manyInline, true);
		check(manyInlineOut.length >= manyInline.length, "20-slab unordered fallback " + manyInlineOut.length);
		var negRange = [];
		for (i in 0...64)
			negRange.push(new MetaNote(-0.0, (i % 9 == 0) ? 0.125 : 0.0, 0, 0, 0));
		var negRangeOut = NoteSOAComponent.encodeNotes(negRange, true);
		check(negRangeOut.length < 64, "negative zero range " + negRangeOut.length);

		var below = [];
		for (i in 0...1023)
			below.push(new MetaNote(i * 0.25, 0.0, 0, 0, 0));
		var belowOut = NoteSOAComponent.encodeNotes(below, true);
		var belowH = bits(belowOut[0]);
		check((belowH & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "1023 range tag");
		check((belowH.low & 0xFF) == 127, "1023 uses 128 chunks");
		check(countRangeBlocks(belowOut) == 8, "1023 range blocks " + countRangeBlocks(belowOut));

		var atThreshold = [];
		for (i in 0...1024)
			atThreshold.push(new MetaNote(i * 0.25, 0.0, 0, 0, 0));
		var atOut = NoteSOAComponent.encodeNotes(atThreshold, true);
		var atH = bits(atOut[0]);
		check((atH & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "1024 range tag");
		check((atH.low & 0xFF) == 255, "1024 uses 256 chunks");
		check(countRangeBlocks(atOut) == 4, "1024 range blocks " + countRangeBlocks(atOut));

		var twoSlabs = [];
		for (i in 0...512) {
			twoSlabs.push(new MetaNote(i * 0.5, 0.0, 0, 0, 0));
			twoSlabs.push(new MetaNote(i * 0.5 + 0.25, 0.0, 1, 0, 0));
		}
		var twoOut = NoteSOAComponent.encodeNotes(twoSlabs, true);
		var twoH = bits(twoOut[0]);
		check((twoH & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "two slab range tag");
		check((twoH.low & 0xFF) == 255, "1024 slice drives both slabs to 256");
		check(countRangeBlocks(twoOut) == 4, "two slab range blocks " + countRangeBlocks(twoOut));

		var allDur = [];
		for (i in 0...1024)
			allDur.push(new MetaNote(i * 0.25, 0.5, 0, 0, 0));
		var allDurOut = NoteSOAComponent.encodeNotes(allDur, true);
		var allDurH = bits(allDurOut[0]);
		check((allDurH & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "all duration range tag");
		check((allDurH.low & 0xFF) == 255, "sustain-heavy 256 block");
		check(((allDurH.low >>> 24) & 0xFF) != 0, "sustain-heavy high slot byte");
		check(countRangeBlocks(allDurOut) == 4, "all duration blocks " + countRangeBlocks(allDurOut));

		var bigPal = [];
		var tick = 0;
		for (c in 0...4) {
			for (j in 0...256) {
				if (c == 0) {
					if (j > 0)
						tick += j;
				} else {
					tick += 1;
				}
				var p = ((tick / 1e10) / 1000.0);
				bigPal.push(new MetaNote(p, 0.0, 0, 0, 0));
			}
		}
		var bigPalOut = NoteSOAComponent.encodeNotes(bigPal, true);
		var bigPalH = bits(bigPalOut[0]);
		check((bigPalH & Int64.make(-65536, 0)) == NoteSOAComponent.TAG_RANGE, "big palette range tag len=" + bigPalOut.length);
		check((bigPalH.low & 0xFF) == 255, "big palette 256 block");
		check(countRangeBlocks(bigPalOut) == 4, "big palette blocks " + countRangeBlocks(bigPalOut));

		Sys.println("SOA_HAXE_ENCODER_OK");
	}
}
