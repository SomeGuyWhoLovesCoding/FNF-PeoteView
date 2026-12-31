	static tfvc::Note tfvcFromChartNote(const ChartNote& cn) {
		tfvc::Note n;
		n.pos = cn.pos;
		n.dur = cn.dur;
		n.idx = cn.idx;
		n.kindLo = cn.kindLo;
		return n;
	}

	bool encodeNoteContentsToDir(const std::vector<ChartNote>& notes, const std::string& dir) {
		std::vector<tfvc::Note> conv;
		conv.reserve(notes.size());
		for (const ChartNote& cn : notes) conv.push_back(tfvcFromChartNote(cn));
		return tfvc::encodeChartDir(dir, conv, tfvc::EncodeOptions());
	}

	bool gatherStoreNotesLocked(std::vector<tfvc::Note>& all) {
		all.clear();
		size_t total = 0;
		for (const auto& u : store.units) total += u.notes.size();
		all.reserve(total);
		for (const auto& u : store.units)
			for (const ChartNote& cn : u.notes) all.push_back(tfvcFromChartNote(cn));
		return true;
	}

	bool encodeStoreContents(std::vector<uint8_t>& out) {
		(void)out;
		return false;
	}

	bool save() {
		std::vector<tfvc::Note> notes;
		std::string target;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			if (filename.empty()) return false;
			gatherStoreNotesLocked(notes);
			target = filename;
		}
		if (!tfvc::encodeChartDir(target, notes, tfvc::EncodeOptions())) return false;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			dirty = false;
		}
		return true;
	}

	bool saveAs(const char* path) {
		if (!path || !*path) return false;
		std::vector<tfvc::Note> notes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			gatherStoreNotesLocked(notes);
		}
		const std::string target(path);
		if (!tfvc::encodeChartDir(target, notes, tfvc::EncodeOptions())) return false;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			filename = target;
			loadedFromDisk = true;
			dirty = false;
		}
		return true;
	}
