

	struct StagedNote {
		double position;
		double duration;
		uint32_t index, type, lane;
		uint64_t extra = 0ull;
	};
	std::vector<StagedNote> stagedNotes;
	struct StagedRange { int64_t lo, hi; };
	std::vector<StagedRange> stagedRanges;

	std::vector<int64_t> addedRanges;
	int32_t addedRangeCount = 0;

	void stageNote(double position, double duration, uint32_t index,
	    uint32_t type, uint32_t lane, uint64_t extra = 0ull) {
		StagedNote sn;
		sn.position = position;
		sn.duration = duration;
		sn.index = index;
		sn.type = type;
		sn.lane = lane;
		sn.extra = extra;
		stagedNotes.push_back(sn);
	}

	void stageRemovalRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedRanges.push_back(sr);
	}

	std::vector<StagedRange> stagedMirrorRanges;

	void clearStaged() {
		stagedNotes.clear();
		stagedRanges.clear();
		stagedMirrorRanges.clear();
		stagedShiftRanges.clear();
		stagedClipRanges.clear();
	}

	void stageMirrorRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedMirrorRanges.push_back(sr);
	}

	std::vector<StagedRange> stagedShiftRanges;

	void stageShiftRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedShiftRanges.push_back(sr);
	}

	void pushAddedRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		if (addedRangeCount > 0) {
			const int64_t lastHi = addedRanges[(size_t)(2 * (addedRangeCount - 1) + 1)];
			if (lo <= lastHi + 1) {
				if (hi > lastHi)
					addedRanges[(size_t)(2 * (addedRangeCount - 1) + 1)] = hi;
				return;
			}
		}
		addedRanges.push_back(lo);
		addedRanges.push_back(hi);
		++addedRangeCount;
	}

	int64_t addNotes() {
		addedRangeCount = 0;
		addedRanges.clear();
		if (stagedNotes.empty()) {
			return 0;
		}
		std::stable_sort(stagedNotes.begin(), stagedNotes.end(),
		    [](const StagedNote& a, const StagedNote& b) { return a.position < b.position; });
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		dirty = true;
		struct Group { size_t begin, count; double position; };
		std::vector<Group> groups;
		{
			size_t i = 0;
			while (i < stagedNotes.size()) {
				size_t j = i + 1;
				while (j < stagedNotes.size()
				    && stagedNotes[j].position == stagedNotes[i].position) ++j;
				Group g;
				g.begin = i; g.count = j - i; g.position = stagedNotes[i].position;
				groups.push_back(g);
				i = j;
			}
		}
		struct Plan { size_t groupIndex, shard, slot; };
		std::vector<Plan> plan;
		plan.reserve(groups.size());
		std::vector<size_t> pendingInShard;
		bool fallback = false;
		for (size_t gi = 0; gi < groups.size() && !fallback; ++gi) {
			const Group& g = groups[gi];
			const size_t ui = store.routeOf(g.position);
			if (ui == store.shardCount()) { fallback = true; break; }
			store.shardLowerBound(ui, g.position);
			if (pendingInShard.size() <= ui) pendingInShard.resize(ui + 1, 0);
			const size_t r = store.shardLowerBound(ui, g.position) + pendingInShard[ui];
			Plan p;
			p.groupIndex = gi;
			p.shard = ui;
			p.slot = r;
			plan.push_back(p);
			pendingInShard[ui] += g.count;
		}
		if (fallback) {
			size_t i = 0;
			int64_t added = 0;
			while (i < stagedNotes.size()) {
				size_t j = i + 1;
				while (j < stagedNotes.size()
				    && stagedNotes[j].position == stagedNotes[i].position) ++j;
				int64_t firstId = -1;
				int64_t got = 0;
				for (size_t k = i; k < j; ++k) {
					const StagedNote& sn = stagedNotes[k];
					const int64_t id = store.add(packNote(sn.position, sn.duration,
					    sn.index, sn.type, sn.lane));
					if (id < 0) continue;
					if (sn.extra > 0ull) store.setNoteExtra(id, sn.extra);
					if (firstId < 0) firstId = id;
					++got;
					++added;
				}
				if (firstId >= 0)
					pushAddedRange(firstId, firstId + got - 1);
				i = j;
			}
			stagedNotes.clear();
			return (int64_t)addedRangesTotal();
		}
		bool shardShared = false;
		{
			std::vector<size_t> evenShards, oddShards;
			for (const Plan& p : plan)
				(p.groupIndex % 2 ? oddShards : evenShards).push_back(p.shard);
			std::sort(evenShards.begin(), evenShards.end());
			std::sort(oddShards.begin(), oddShards.end());
			size_t a = 0, b = 0;
			while (a < evenShards.size() && b < oddShards.size()) {
				if (evenShards[a] == oddShards[b]) { shardShared = true; break; }
				if (evenShards[a] < oddShards[b]) ++a; else ++b;
			}
		}
		auto commitHalf = [&](const std::vector<size_t>& idxs) {
			for (size_t which : idxs) {
				const Plan& p = plan[which];
				const Group& g = groups[p.groupIndex];
				std::vector<ChartNote> cns;
				std::vector<uint64_t> exts;
				cns.reserve(g.count);
				exts.reserve(g.count);
				for (size_t k = g.begin; k < g.begin + g.count; ++k) {
					const StagedNote& sn = stagedNotes[k];
					cns.push_back(packNote(sn.position, sn.duration, sn.index, sn.type, sn.lane));
					exts.push_back(sn.extra);
				}
				store.insertPlanned(p.shard, p.slot, cns.data(), g.count, exts.data());
			}
		};
		if (!shardShared && plan.size() >= 2) {
			std::vector<size_t> evenIdx, oddIdx;
			for (size_t pi = 0; pi < plan.size(); ++pi)
				(plan[pi].groupIndex % 2 ? oddIdx : evenIdx).push_back(pi);
			chart_dual_run([&] { commitHalf(evenIdx); }, [&] { commitHalf(oddIdx); });
		}
		else {
			std::vector<size_t> allIdx(plan.size());
			for (size_t pi = 0; pi < plan.size(); ++pi) allIdx[pi] = pi;
			commitHalf(allIdx);
		}
		std::vector<size_t> writtenShards;
		for (const Plan& p : plan)
			writtenShards.push_back(p.shard);
		std::sort(writtenShards.begin(), writtenShards.end());
		writtenShards.erase(std::unique(writtenShards.begin(), writtenShards.end()), writtenShards.end());
		store.rebuildAccounting(writtenShards);
		for (const Plan& p : plan) {
			const Group& g = groups[p.groupIndex];
			const int64_t firstId = store.shardBaseId(p.shard) + (int64_t)p.slot;
			pushAddedRange(firstId, firstId + (int64_t)g.count - 1);
		}
		stagedNotes.clear();
		return (int64_t)addedRangesTotal();
	}

	int64_t addedRangesTotal() const {
		int64_t n = 0;
		for (int32_t k = 0; k < addedRangeCount; ++k)
			n += addedRanges[(size_t)(2 * k + 1)] - addedRanges[(size_t)(2 * k)] + 1;
		return n;
	}

	int64_t mirrorNotes(int32_t indexLo, int32_t indexHi) {
		if (stagedMirrorRanges.empty()) return 0;
		uint32_t lo = (uint32_t)indexLo, hi = (uint32_t)indexHi;
		if (hi < lo) { const uint32_t t = lo; lo = hi; hi = t; }
		const uint32_t sum = lo + hi;
		std::vector<StagedRange> ranges;
		ranges.swap(stagedMirrorRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		int64_t flipped = 0;
		for (const StagedRange& sr : ranges)
			flipped += store.mirrorIndexRange(sr.lo, sr.hi, sum);
		if (flipped > 0) dirty = true;
		return flipped;
	}

	int64_t shiftNotes(int32_t dIndex, int32_t dLane, int32_t mania,
	    int32_t strumlineCount) {
		if (stagedShiftRanges.empty()) return 0;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		if (strumlineCount > 256) strumlineCount = 256;
		const uint32_t m = (uint32_t)mania, s = (uint32_t)strumlineCount;
		auto wrapMod = [](int64_t v, uint32_t mod) -> uint32_t {
			if (mod <= 1u) return 0u;
			const int64_t r = v % (int64_t)mod;
			return (uint32_t)(r < 0 ? r + mod : r);
		};
		std::vector<StagedRange> ranges;
		ranges.swap(stagedShiftRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		int64_t shifted = 0;
		for (const StagedRange& sr : ranges)
			shifted += store.shiftRange(sr.lo, sr.hi, dIndex, dLane, m, s);
		if (shifted > 0) dirty = true;
		return shifted;
	}

	struct EdNote {
		double pos = 0.0;
		double dur = 0.0;
		int64_t idx = 0;
		int64_t type = 0;
		int64_t lane = 0;
		uint64_t extra = 0ull;
		bool operator==(const EdNote& o) const {
			return pos == o.pos && dur == o.dur && idx == o.idx && type == o.type && lane == o.lane;
		}
	};

	int64_t edFindNoteByFields(double position, double duration, int32_t index, int32_t type, int32_t lane) {
		EdNote d;
		d.pos = position;
		d.dur = duration;
		d.idx = (int64_t)(uint32_t)index;
		d.type = (int64_t)(uint32_t)type & 0xFFFFFF;
		d.lane = (int64_t)(uint32_t)lane & 0xFF;
		return edFindNoteByData(d);
	}

	bool edReadNote(int64_t id, EdNote& out) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		if (!getNoteFields(id, p, d, k)) return false;
		out.pos = p;
		out.dur = d;
		out.idx = (int64_t)(k >> 32);
		out.type = (int64_t)((k >> 8) & 0xFFFFFFu);
		out.lane = (int64_t)(k & 0xFFu);
		out.extra = store.getNoteExtra(id);
		return true;
	}

	bool edNoteMatches(int64_t id, const EdNote& d) {
		EdNote n;
		if (id < 0 || id >= (int64_t)store.size()) return false;
		if (!edReadNote(id, n)) return false;
		return n == d;
	}

	std::vector<EdRange> edReadAddedRanges() const {
		std::vector<EdRange> out;
		for (int32_t k = 0; k < addedRangeCount; ++k) {
			const int64_t lo = addedRanges[(size_t)(2 * k)];
			const int64_t hi = addedRanges[(size_t)(2 * k + 1)];
			if (lo >= 0 && hi >= lo) {
				EdRange r; r.lo = lo; r.hi = hi;
				out.push_back(r);
			}
		}
		return out;
	}

	std::vector<EdRange> edBulkAdd(const std::vector<EdNote>& datas) {
		std::vector<EdRange> out;
		if (datas.empty()) return out;
		clearStaged();
		for (const EdNote& d : datas)
			stageNote(d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane, d.extra);
		if (addNotes() <= 0) return out;
		return edReadAddedRanges();
	}

	int64_t edSilentAdd(const EdNote& d) {
		const int64_t id = addNote(d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (id >= 0) {
			if (d.extra > 0ull) store.setNoteExtra(id, d.extra);
			edRemapForInsert(id);
		}
		return id;
	}

	int64_t edSilentInsertAt(int64_t id, const EdNote& d) {
		const int64_t got = insertNoteAtId(id, d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (got >= 0) {
			if (d.extra > 0ull) store.setNoteExtra(got, d.extra);
			edRemapForInsert(got);
		}
		return got;
	}

	void edSilentRemove(int64_t id) {
		if (id < 0 || id >= (int64_t)store.size()) return;
		removeNote(id);
		edRemapForRemove(id);
	}

	int64_t edSilentReplace(int64_t oldId, const EdNote& d) {
		const bool wasSelected = edIsSelected(oldId);
		const int64_t newId = replaceNoteAtId(oldId, d.pos, d.dur,
			(uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (newId < 0) return -1;
		if (d.extra > 0ull) store.setNoteExtra(newId, d.extra);
		if (newId != oldId) {
			edRemapForRemove(oldId);
			edRemapForInsert(newId);
			if (wasSelected && !edIsSelected(newId)) edInsertId(newId);
		} else if (wasSelected && !edIsSelected(newId)) {
			edInsertId(newId);
		}
		return newId;
	}

	int64_t edMirrorCommit(const std::vector<EdRange>& ranges, uint32_t indexLo, uint32_t indexHi) {
		if (ranges.empty()) return 0;
		clearStaged();
		for (const EdRange& r : ranges) stageMirrorRange(r.lo, r.hi);
		return mirrorNotes((int32_t)indexLo, (int32_t)indexHi);
	}

	int64_t edShiftCommit(const std::vector<EdRange>& ranges, int32_t dIndex, int32_t dLane,
			int32_t mania, int32_t strumlineCount) {
		if (ranges.empty()) return 0;
		clearStaged();
		for (const EdRange& r : ranges) stageShiftRange(r.lo, r.hi);
		return shiftNotes(dIndex, dLane, mania, strumlineCount);
	}

	int64_t edFindNoteByData(const EdNote& d) {
		const int64_t len = (int64_t)store.size();
		if (len <= 0) return -1;
		int64_t i = store.lowerBoundPos(d.pos);
		for (; i < len; ++i) {
			EdNote n;
			if (!edReadNote(i, n)) break;
			if (n.pos != d.pos) break;
			if (n == d) return i;
		}
		return -1;
	}

	int64_t edAdd(double position, double duration, int32_t index, int32_t type, int32_t lane) {
		EdNote d;
		d.pos = position; d.dur = duration;
		d.idx = (int64_t)(uint32_t)index; d.type = (int64_t)(uint32_t)type & 0xFFFFFF; d.lane = (int64_t)(uint32_t)lane & 0xFF;
		std::vector<EdNote> one; one.push_back(d);
		const std::vector<EdRange> ranges = edBulkAdd(one);
		if (ranges.empty()) return -1;
		edRemapForInsertSpan(ranges);
		EdCmd cmd;
		cmd.kind = 0;
		EdNote after;
		if (edReadNote(ranges[0].lo, after)) cmd.afters.push_back(after);
		cmd.addedRanges = ranges;
		cmd.ids.push_back(ranges[0].lo);
		edPushCmd(std::move(cmd));
		return ranges[0].lo;
	}

	int64_t edAddJack(double firstPos, double lastPos, double duration, uint64_t count, int32_t index, int32_t type, int32_t lane) {
		if (count == 0ull) return 0;
		const uint64_t materializeMax = 200000ull;
		uint64_t firstUs = 0ull, lastUs = 0ull;
		const double firstScaled = firstPos * 1000000.0;
		const double lastScaled = lastPos * 1000000.0;
		if (std::isfinite(firstScaled) && firstScaled > 0.0)
			firstUs = (uint64_t)std::llround(firstScaled);
		if (std::isfinite(lastScaled) && lastScaled > 0.0)
			lastUs = (uint64_t)std::llround(lastScaled);
		uint64_t deltaUs = 0ull;
		if (count > 1ull && lastUs > firstUs) {
			const double d = (double)(lastUs - firstUs) / (double)(count - 1ull);
			deltaUs = (uint64_t)std::llround(d);
		}
		if (count > tfvc::kCompactStackThreshold && (deltaUs == 0ull || count > materializeMax)) {
			if (format != 1) return 0;
			EdNote d;
			d.pos = firstPos;
			d.dur = duration > 0.0 ? duration : 0.0;
			d.idx = (int64_t)(uint32_t)index;
			d.type = (int64_t)(uint32_t)type & 0xFFFFFF;
			d.lane = (int64_t)(uint32_t)lane & 0xFF;
			d.extra = count - 1ull;
			int64_t id = -1;
			{
				std::unique_lock<std::shared_mutex> lk(dataMutex);
				id = store.add(packNote(firstPos, duration, (uint32_t)index,
					(uint32_t)type, (uint32_t)lane));
				if (id >= 0) store.setNoteExtra(id, d.extra);
				dirty = true;
			}
			if (id < 0) return 0;
			std::vector<EdRange> ranges;
			EdRange r; r.lo = id; r.hi = id;
			ranges.push_back(r);
			edRemapForInsertSpan(ranges);
			EdCmd cmd;
			cmd.kind = 0;
			cmd.afters.push_back(d);
			cmd.addedRanges = ranges;
			cmd.ids.push_back(id);
			edPushCmd(std::move(cmd));
			return 1;
		}
		if (count > materializeMax) return 0;
		std::vector<EdNote> datas;
		datas.reserve((size_t)count);
		for (uint64_t i = 0; i < count; ++i) {
			EdNote d;
			d.pos = count == 1ull ? firstPos : firstPos + (lastPos - firstPos) * (double)i / (double)(count - 1ull);
			d.dur = duration;
			d.idx = (int64_t)(uint32_t)index;
			d.type = (int64_t)(uint32_t)type & 0xFFFFFF;
			d.lane = (int64_t)(uint32_t)lane & 0xFF;
			datas.push_back(d);
		}
		const std::vector<EdRange> ranges = edBulkAdd(datas);
		if (ranges.empty()) return 0;
		edRemapForInsertSpan(ranges);
		int64_t added = 0;
		for (const EdRange& r : ranges) added += r.hi - r.lo + 1;
		EdCmd cmd;
		cmd.kind = 5;
		cmd.afters = datas;
		cmd.addedRanges = ranges;
		edPushCmd(std::move(cmd));
		return added;
	}

	int64_t edReplace(int64_t oldId, double position, double duration, int32_t index, int32_t type, int32_t lane) {
		if (oldId < 0 || oldId >= (int64_t)store.size()) return -1;
		EdNote before;
		if (!edReadNote(oldId, before)) return -1;
		EdNote wanted;
		wanted.pos = position;
		wanted.dur = duration;
		wanted.idx = (int64_t)(uint32_t)index;
		wanted.type = (int64_t)(uint32_t)type & 0xFFFFFF;
		wanted.lane = (int64_t)(uint32_t)lane & 0xFF;
		const int64_t newId = edSilentReplace(oldId, wanted);
		if (newId < 0) return -1;
		EdNote after;
		if (!edReadNote(newId, after)) return -1;
		EdCmd cmd;
		cmd.kind = 2;
		cmd.befores.push_back(before);
		cmd.afters.push_back(after);
		cmd.ids.push_back(oldId);
		cmd.ids.push_back(newId);
		edPushCmd(std::move(cmd));
		return newId;
	}

	bool edMirrorSelection() {
		if (edSelection.empty()) return false;
		uint32_t indexLo = 0xFFFFFFFFu, indexHi = 0u;
		int64_t seen = 0;
		const int64_t len = (int64_t)store.size();
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);
			for (const EdRange& r : edSelection) {
				const int64_t lo = r.lo < 0 ? 0 : r.lo;
				const int64_t hi = r.hi >= len ? len - 1 : r.hi;
				if (lo > hi) continue;
				uint32_t mn = 0xFFFFFFFFu, mx = 0u;
				const int64_t hit = store.indexBoundsRange(lo, hi, mn, mx);
				if (hit <= 0) continue;
				seen += hit;
				if (mn < indexLo) indexLo = mn;
				if (mx > indexHi) indexHi = mx;
			}
		}
		if (seen <= 0 || indexLo > indexHi) return false;
		const int64_t flipped = edMirrorCommit(edSelection, indexLo, indexHi);
		if (flipped <= 0) return false;
		EdCmd cmd;
		cmd.kind = 3;
		EdNote axis;
		axis.idx = (int64_t)indexLo;
		axis.lane = (int64_t)indexHi;
		cmd.befores.push_back(axis);
		cmd.addedRanges = edSelection;
		edPushCmd(std::move(cmd));
		return true;
	}

	bool edShiftSelection(int32_t dIndex, int32_t dLane, int32_t mania, int32_t strumlineCount) {
		if (edSelection.empty()) return false;
		if (dIndex == 0 && dLane == 0) return false;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		if (strumlineCount > 256) strumlineCount = 256;
		const uint32_t normIndex = (uint32_t)((((int64_t)dIndex % mania) + mania) % mania);
		const uint32_t normLane = (uint32_t)((((int64_t)dLane % strumlineCount) + strumlineCount) % strumlineCount);
		if (normIndex == 0u && normLane == 0u) return false;
		const int64_t shifted = edShiftCommit(edSelection, (int32_t)normIndex, (int32_t)normLane, mania, strumlineCount);
		if (shifted <= 0) return false;
		EdCmd cmd;
		cmd.kind = 4;
		EdNote d;
		d.dur = (double)normIndex;
		d.idx = (int64_t)normLane;
		d.type = (int64_t)mania;
		d.lane = (int64_t)strumlineCount;
		cmd.befores.push_back(d);
		cmd.addedRanges = edSelection;
		edPushCmd(std::move(cmd));
		return true;
	}

	int64_t edSetHoldDurationMs(int64_t id, double durMs, double stepMs) {
		if (stepMs > 0.0) durMs = std::floor(durMs / stepMs + 0.5) * stepMs;
		if (!(durMs > 0.0)) durMs = 0.0;
		if (durMs > 16777215.0) durMs = 16777215.0;
		EdNote old;
		if (!edReadNote(id, old)) return -1;
		const double newDur = durMs;
		if (newDur == old.dur) return id;
		return edReplace(id, old.pos, newDur, (int32_t)(uint32_t)old.idx,
			(int32_t)(uint32_t)old.type, (int32_t)(uint32_t)old.lane);
	}

	int64_t edRetypeHeld(int64_t id, int32_t penType) {
		EdNote old;
		if (!edReadNote(id, old)) return -1;
		if ((int32_t)(uint32_t)old.type == penType) return id;
		return edReplace(id, old.pos, old.dur, (int32_t)(uint32_t)old.idx, penType,
			(int32_t)(uint32_t)old.lane);
	}

	int32_t getAddedRangeCount() const { return addedRangeCount; }
	int64_t getAddedRangeLo(int32_t at) const {
		if (at < 0 || at >= addedRangeCount) return -1;
		return addedRanges[(size_t)(2 * at)];
	}
	int64_t getAddedRangeHi(int32_t at) const {
		if (at < 0 || at >= addedRangeCount) return -1;
		return addedRanges[(size_t)(2 * at + 1)];
	}
