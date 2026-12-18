#ifndef NOTE_SOA_H
#define NOTE_SOA_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <vector>
#include <unordered_map>

// Flat slab-command note block. One array only; no header or directory.
//
// Every element is one 64-bit slot in a double array. Command slots are quiet
// NaNs tagged by their top 16 bits. Bits 32..47 hold a 16-bit duration mask for
// the next notes, and bits 0..31 hold a signed delta:
//   LANEINC  adds delta to the current lane
//   TYPEINC  adds delta to the current type
//   INDEXINC adds delta to the current index
//   DURMASK  adds no field delta; only supplies the next 16 duration bits
//   ORDER    marks an inline-ordered block (fallback for unsorted/tie-conflict input)
// Each prepared block starts with lane=0, type=0, index=0.
//
// Normal blocks are field slabs in first-appearance order (or sorted
// lane/type/index order when that is needed to match equal-position ties): one
// LANEINC/TYPEINC/INDEXINC run announces a slab's fields, then the whole slab
// of raw positions (and optional raw durations) for that field combination
// follows. The reader merges the sorted slabs by position, breaking
// equal-position ties by slab order, so the original chart order comes back. A tie order that cannot merge
// cleanly falls back to the inline command stream, where a field change starts
// the next note immediately; that stream always carries an ORDER marker when
// its slab keys are unique, otherwise repeated slab keys select inline order.
//
// Bit k of a command's duration mask says whether note k after that command
// (k = 0..15) has a duration slot. Notes without a field change continue to
// consume the active mask. If a duration is needed after those 16 notes, a
// DURMASK command refreshes the mask before that note.
//
// Every note has one raw 64-bit position slot. A note whose mask bit is set
// has one raw 64-bit duration slot immediately after its position. Positions
// and durations are never sign-flipped or replaced by carriers, so all their
// bits (including negative positions and -0.0) are preserved.

static constexpr uint64_t kNoteSoaTagMask = 0xFFFF000000000000ull;
static constexpr uint64_t kNoteSoaTagLaneInc = 0x7FF9000000000000ull;
static constexpr uint64_t kNoteSoaTagTypeInc = 0x7FFA000000000000ull;
static constexpr uint64_t kNoteSoaTagIndexInc = 0x7FFB000000000000ull;
static constexpr uint64_t kNoteSoaTagDurMask = 0x7FFC000000000000ull;
static constexpr uint64_t kNoteSoaTagOrder = 0x7FFD000000000000ull;

enum NoteSoaCmdKind : uint32_t {
	kNoteSoaCmdNone = 0,
	kNoteSoaCmdLaneInc = 1,
	kNoteSoaCmdTypeInc = 2,
	kNoteSoaCmdIndexInc = 3,
	kNoteSoaCmdDurMask = 4,
	kNoteSoaCmdOrder = 5
};

static inline uint64_t noteSoaBits(double v) {
	uint64_t b = 0;
	std::memcpy(&b, &v, 8);
	return b;
}

static inline double noteSoaDouble(uint64_t b) {
	double v = 0.0;
	std::memcpy(&v, &b, 8);
	return v;
}

static inline bool noteSoaIsNeg(double v) {
	return (noteSoaBits(v) >> 63) != 0;
}

static inline uint32_t noteSoaCmdKindBits(uint64_t bits) {
	const uint64_t tag = bits & kNoteSoaTagMask;
	if (tag == kNoteSoaTagLaneInc) return kNoteSoaCmdLaneInc;
	if (tag == kNoteSoaTagTypeInc) return kNoteSoaCmdTypeInc;
	if (tag == kNoteSoaTagIndexInc) return kNoteSoaCmdIndexInc;
	if (tag == kNoteSoaTagDurMask) return kNoteSoaCmdDurMask;
	if (tag == kNoteSoaTagOrder) return kNoteSoaCmdOrder;
	return kNoteSoaCmdNone;
}

static inline uint32_t noteSoaCmdKind(double v) {
	return noteSoaCmdKindBits(noteSoaBits(v));
}

static inline uint32_t noteSoaCmdMaskBits(uint64_t bits) {
	return (uint32_t)((bits >> 32) & 0xFFFFu);
}

static inline uint32_t noteSoaCmdMask(double v) {
	return noteSoaCmdMaskBits(noteSoaBits(v));
}

static inline int32_t noteSoaSigned32(uint32_t u) {
	return u <= 0x7FFFFFFFu ? (int32_t)u : (int32_t)((int64_t)u - 0x100000000LL);
}

static inline int32_t noteSoaAdd32(int32_t a, int32_t b) {
	return noteSoaSigned32((uint32_t)a + (uint32_t)b);
}

static inline int32_t noteSoaDelta32(uint32_t to, uint32_t from) {
	return noteSoaSigned32(to - from);
}

static inline uint64_t noteSoaIncBits(uint64_t tag, int32_t delta) {
	return tag | (uint64_t)(uint32_t)delta;
}

static inline uint64_t noteSoaCmdBits(uint64_t tag, uint32_t mask, int32_t delta) {
	return tag | ((uint64_t)(mask & 0xFFFFu) << 32) | (uint64_t)(uint32_t)delta;
}

static inline uint64_t noteSoaElemU64(const void* base, uint64_t elem) {
	uint64_t v = 0;
	std::memcpy(&v, reinterpret_cast<const uint8_t*>(base) + elem * 8u, 8);
	return v;
}

static inline double noteSoaElemDouble(const void* base, uint64_t elem) {
	double v = 0.0;
	std::memcpy(&v, reinterpret_cast<const uint8_t*>(base) + elem * 8u, 8);
	return v;
}

static inline int32_t noteSoaCmdKindAt(const void* base, uint64_t elem) {
	return (int32_t)noteSoaCmdKindBits(noteSoaElemU64(base, elem));
}

static inline int32_t noteSoaCmdDeltaAt(const void* base, uint64_t elem) {
	return noteSoaSigned32((uint32_t)noteSoaElemU64(base, elem));
}

static inline uint32_t noteSoaCmdMaskAt(const void* base, uint64_t elem) {
	return noteSoaCmdMaskBits(noteSoaElemU64(base, elem));
}

struct NoteSoaNote {
	double pos = 0.0;
	double dur = 0.0;
	uint32_t idx = 0;
	uint32_t type = 0;
	uint32_t lane = 0;
};

struct NoteSoaReader {
	struct Slab {
		uint32_t lane = 0;
		uint32_t type = 0;
		uint32_t idx = 0;
		uint32_t begin = 0;
		uint32_t end = 0;
	};
	struct Entry {
		double pos = 0.0;
		uint32_t durElem = 0xFFFFFFFFu;
	};
	struct HeapNode {
		double pos = 0.0;
		uint32_t slab = 0;
		uint32_t entry = 0;
	};

	const double* elems = nullptr;
	uint64_t elemCount = 0;
	uint64_t at = 0;
	uint64_t commands = 0;
	uint64_t masks = 0;
	bool ok = true;

	std::vector<Slab> slabs_;
	std::vector<Entry> entries_;
	std::vector<HeapNode> heap_;
	bool parsed_ = false;
	bool inlineMode_ = false;
	uint64_t emitted_ = 0;
	uint64_t inlineEntry_ = 0;
	uint32_t inlineSlab_ = 0;

	static bool heapLess(const HeapNode& a, const HeapNode& b) {
		if (a.pos < b.pos) return true;
		if (b.pos < a.pos) return false;
		return a.slab < b.slab;
	}

	void heapSiftDown(size_t i) {
		const size_t n = heap_.size();
		while (true) {
			const size_t l = i * 2u + 1u;
			if (l >= n) break;
			size_t smallest = l;
			const size_t r = l + 1u;
			if (r < n && heapLess(heap_[r], heap_[l])) smallest = r;
			if (!heapLess(heap_[smallest], heap_[i])) break;
			const HeapNode t = heap_[i];
			heap_[i] = heap_[smallest];
			heap_[smallest] = t;
			i = smallest;
		}
	}

	void clearScan() {
		slabs_.clear();
		entries_.clear();
		heap_.clear();
		parsed_ = false;
		inlineMode_ = false;
		emitted_ = 0;
		inlineEntry_ = 0;
		inlineSlab_ = 0;
	}

	void reset(const double* data, uint64_t count) {
		elems = data;
		elemCount = count;
		at = 0;
		commands = 0;
		masks = 0;
		ok = true;
		clearScan();
		if (count == 0) {
			parsed_ = true;
			return;
		}
		if (!data || count > 0xFFFFFFFFull) {
			ok = false;
			return;
		}
		try {
			uint32_t curLane = 0, curType = 0, curIdx = 0;
			uint32_t durMask = 0, durLeft = 0;
			uint64_t i = 0;
			while (i < elemCount) {
				const uint64_t bits = noteSoaElemU64(elems, i);
				const uint32_t kind = noteSoaCmdKindBits(bits);
				if (kind == kNoteSoaCmdOrder) {
					inlineMode_ = true;
					++i;
					continue;
				}
				if (kind == kNoteSoaCmdDurMask) {
					if (slabs_.empty()) {
						Slab s;
						s.lane = curLane;
						s.type = curType;
						s.idx = curIdx;
						s.begin = (uint32_t)entries_.size();
						s.end = s.begin;
						slabs_.push_back(s);
					}
					durMask = noteSoaCmdMaskBits(bits);
					durLeft = 16;
					++masks;
					++i;
					continue;
				}
				if (kind == kNoteSoaCmdLaneInc || kind == kNoteSoaCmdTypeInc || kind == kNoteSoaCmdIndexInc) {
					const int32_t delta = noteSoaSigned32((uint32_t)bits);
					uint32_t nLane = curLane, nType = curType, nIdx = curIdx;
					if (kind == kNoteSoaCmdLaneInc) {
						nLane = (uint32_t)noteSoaAdd32((int32_t)curLane, delta);
						if (nLane > 0xFFu) {
							ok = false;
							return;
						}
					} else if (kind == kNoteSoaCmdTypeInc) {
						nType = (uint32_t)noteSoaAdd32((int32_t)curType, delta);
						if (nType > 0xFFFFFFu) {
							ok = false;
							return;
						}
					} else {
						nIdx = (uint32_t)noteSoaAdd32((int32_t)curIdx, delta);
					}
					const bool needNew = slabs_.empty()
						|| slabs_.back().end > slabs_.back().begin;
					curLane = nLane;
					curType = nType;
					curIdx = nIdx;
					if (needNew) {
						Slab s;
						s.lane = curLane;
						s.type = curType;
						s.idx = curIdx;
						s.begin = (uint32_t)entries_.size();
						s.end = s.begin;
						slabs_.push_back(s);
					} else {
						slabs_.back().lane = curLane;
						slabs_.back().type = curType;
						slabs_.back().idx = curIdx;
					}
					durMask = noteSoaCmdMaskBits(bits);
					durLeft = 16;
					++commands;
					++i;
					continue;
				}
				const double pos = noteSoaDouble(bits);
				if (!std::isfinite(pos)) {
					ok = false;
					return;
				}
				if (slabs_.empty()) {
					Slab s;
					s.lane = curLane;
					s.type = curType;
					s.idx = curIdx;
					s.begin = (uint32_t)entries_.size();
					s.end = s.begin;
					slabs_.push_back(s);
				}
				if (entries_.size() >= 0xFFFFFFFFu) {
					ok = false;
					return;
				}
				Entry e;
				e.pos = pos;
				e.durElem = 0xFFFFFFFFu;
				++i;
				bool hasDur = false;
				if (durLeft > 0) {
					hasDur = (durMask & 1u) != 0;
					durMask >>= 1;
					--durLeft;
				}
				if (hasDur) {
					if (i >= elemCount) {
						ok = false;
						return;
					}
					const double d = noteSoaElemDouble(elems, i);
					if (!std::isfinite(d) || !(d > 0.0)) {
						ok = false;
						return;
					}
					e.durElem = (uint32_t)i;
					++i;
				}
				entries_.push_back(e);
				slabs_.back().end = (uint32_t)entries_.size();
			}
			for (size_t si = 0; si < slabs_.size(); ++si) {
				if (slabs_[si].end <= slabs_[si].begin || slabs_[si].end > entries_.size()) {
					ok = false;
					return;
				}
			}
			if (!slabs_.empty() && entries_.empty()) {
				ok = false;
				return;
			}
			if (!inlineMode_ && slabs_.size() > 1) {
				std::unordered_map<uint64_t, uint32_t> seenKeys;
				for (size_t si = 0; si < slabs_.size(); ++si) {
					const Slab& s = slabs_[si];
					const uint64_t key = ((uint64_t)s.idx << 32)
						| ((uint64_t)s.type << 8) | (uint64_t)s.lane;
					if (!seenKeys.emplace(key, (uint32_t)si).second) {
						inlineMode_ = true;
						break;
					}
				}
			}
			if (!inlineMode_) {
				heap_.resize(slabs_.size());
				for (size_t si = 0; si < slabs_.size(); ++si) {
					const Slab& s = slabs_[si];
					const Entry& e = entries_[s.begin];
					heap_[si].pos = e.pos;
					heap_[si].slab = (uint32_t)si;
					heap_[si].entry = s.begin;
				}
				for (size_t k = heap_.size() / 2u; k-- > 0;) heapSiftDown(k);
			}
			at = elemCount;
			parsed_ = true;
		} catch (...) {
			ok = false;
			clearScan();
		}
	}

	bool next(NoteSoaNote& out) {
		if (!ok || !parsed_ || !elems) {
			ok = false;
			return false;
		}
		if (inlineMode_) {
			if (inlineEntry_ >= entries_.size()) {
				ok = false;
				return false;
			}
			while (inlineSlab_ < slabs_.size() && inlineEntry_ >= slabs_[inlineSlab_].end)
				++inlineSlab_;
			if (inlineSlab_ >= slabs_.size() || inlineEntry_ < slabs_[inlineSlab_].begin) {
				ok = false;
				return false;
			}
			const Slab& s = slabs_[inlineSlab_];
			const Entry& e = entries_[(size_t)inlineEntry_];
			out.pos = e.pos;
			out.dur = e.durElem == 0xFFFFFFFFu ? 0.0 : noteSoaElemDouble(elems, e.durElem);
			out.idx = s.idx;
			out.type = s.type;
			out.lane = s.lane;
			++inlineEntry_;
			++emitted_;
			return true;
		}
		if (heap_.empty()) {
			ok = false;
			return false;
		}
		const HeapNode top = heap_[0];
		const Slab& s = slabs_[top.slab];
		const Entry& e = entries_[top.entry];
		out.pos = top.pos;
		out.dur = e.durElem == 0xFFFFFFFFu ? 0.0 : noteSoaElemDouble(elems, e.durElem);
		out.idx = s.idx;
		out.type = s.type;
		out.lane = s.lane;
		++emitted_;
		const uint32_t nextEntry = top.entry + 1u;
		if (nextEntry < s.end) {
			heap_[0].entry = nextEntry;
			heap_[0].pos = entries_[nextEntry].pos;
			heapSiftDown(0);
		} else {
			heap_[0] = heap_.back();
			heap_.pop_back();
			if (!heap_.empty()) heapSiftDown(0);
		}
		return true;
	}
};

#endif
