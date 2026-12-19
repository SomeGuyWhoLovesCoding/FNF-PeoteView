#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <map>
#include <string>
#include <vector>

int main() {
	using namespace fvc6;
	MappedFile map;
	if (!map.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-spam-768.fvc")) return 1;
	const uint8_t* data = map.data();
	const size_t size = map.size();
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return 2;
	struct Key {
		uint8_t flags, cm, mode;
		bool hasNormal;
		bool operator<(const Key& o) const {
			if (flags != o.flags) return flags < o.flags;
			if (cm != o.cm) return cm < o.cm;
			if (mode != o.mode) return mode < o.mode;
			return hasNormal < o.hasNormal;
		}
	};
	struct Info { int count = 0; uint32_t first = 0; uint64_t notes = 0; std::string ex; };
	std::map<Key, Info> classes;
	for (uint32_t si = 0; si < pf.hdr.shardCount; ++si) {
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, si, rec)) { std::printf("rec fail %u\n", si); return 3; }
		if (!rec.hybrid || rec.denseCount == 0) continue;
		ParsedFileShardRecord drec;
		if (!parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) { std::printf("drec fail %u\n", si); return 4; }
		const uint8_t* body = drec.body;
		const size_t metaBytes = constMetaBytes(drec.meta.constMask);
		const uint8_t* ps = body + metaBytes;
		const uint8_t* end = ps + drec.meta.posBytes;
		const uint8_t* p = ps;
		int64_t fd = 0; uint64_t rows = 0;
		getSVar(p, end, fd);
		getVar(p, end, rows);
		const uint8_t mode = *p++;
		Key key{drec.meta.flags, drec.meta.constMask, mode, rec.normalCount > 0};
		Info& inf = classes[key];
		++inf.count;
		if (inf.first == 0 || si < inf.first) inf.first = si;
		inf.notes += rec.noteCount;
		if (inf.ex.empty()) {
			char buf[256];
			std::snprintf(buf, sizeof(buf), "shard=%u rows=%llu dense=%llu normal=%llu posBytes=%llu durBytes=%llu idxBytes=%llu laneBytes=%llu hex=%02x%02x%02x%02x%02x%02x%02x%02x",
				si, (unsigned long long)rows, (unsigned long long)rec.denseCount,
				(unsigned long long)rec.normalCount, (unsigned long long)drec.meta.posBytes,
				(unsigned long long)drec.meta.durBytes, (unsigned long long)drec.meta.idxBytes,
				(unsigned long long)drec.meta.laneBytes,
				drec.meta.posBytes > 0 ? ps[0] : 0, drec.meta.posBytes > 1 ? ps[1] : 0,
				drec.meta.posBytes > 2 ? ps[2] : 0, drec.meta.posBytes > 3 ? ps[3] : 0,
				drec.meta.posBytes > 4 ? ps[4] : 0, drec.meta.posBytes > 5 ? ps[5] : 0,
				drec.meta.posBytes > 6 ? ps[6] : 0, drec.meta.posBytes > 7 ? ps[7] : 0);
			inf.ex = buf;
		}
	}
	for (const auto& kv : classes) {
		const Key& k = kv.first;
		const Info& in = kv.second;
		std::printf("count=%d flags=0x%02X cm=0x%02X mode=0x%02X normal=%d notes=%llu %s\n",
			in.count, k.flags, k.cm, k.mode, k.hasNormal ? 1 : 0,
			(unsigned long long)in.notes, in.ex.c_str());
	}
	// examine mode 0x80 shard header fully
	for (const auto& kv : classes) {
		if (kv.first.mode != 0x80) continue;
		ParsedFileShardRecord rec;
		fileShardRecordFromDir(pf, data, kv.second.first, rec);
		ParsedFileShardRecord drec;
		parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec);
		const size_t metaBytes = constMetaBytes(drec.meta.constMask);
		const uint8_t* ps = drec.body + metaBytes;
		std::printf("mode80 shard=%u posBytes=%llu hex=", kv.second.first, (unsigned long long)drec.meta.posBytes);
		for (size_t i = 0; i < std::min<size_t>((size_t)drec.meta.posBytes, 40); ++i)
			std::printf("%02x", ps[i]);
		std::printf("\n");
		break;
	}
	return 0;
}
