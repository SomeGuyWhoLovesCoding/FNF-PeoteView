
	static fvc8::Note fvc8FromChartNote(const ChartNote& cn) {
		fvc8::Note n;
		n.pos = cn.pos;
		n.dur = cn.dur;
		n.idx = cn.idx;
		n.kindLo = cn.kindLo;
		return n;
	}

	static bool encodeNoteContents(const std::vector<ChartNote>& notes, std::vector<uint8_t>& out) {
		std::vector<fvc8::Note> conv;
		conv.reserve(notes.size());
		for (const ChartNote& cn : notes) conv.push_back(fvc8FromChartNote(cn));
		return fvc8::encodeFile(conv, out);
	}

	bool encodeStoreContents(std::vector<uint8_t>& out) {
		out.clear();
		std::vector<fvc8::Note> all;
		std::vector<fvc8::SpamTrack> tracks;
		if (editorMode) {
			size_t total = 0;
			for (const auto& u : store.units) total += u.notes.size();
			all.reserve(total);
			for (const auto& u : store.units)
				for (const ChartNote& cn : u.notes) all.push_back(fvc8FromChartNote(cn));
			for (const EditorMarker& m : editorMarkers) tracks.push_back(m.track);
		} else {
			size_t total = 0;
			for (const auto& u : store.units) total += u.spam ? 0 : u.notes.size();
			all.reserve(total);
			for (const auto& u : store.units) {
				if (u.spam) {
					for (const auto& t : u.spamTracks) tracks.push_back(t);
					continue;
				}
				for (const ChartNote& cn : u.notes) all.push_back(fvc8FromChartNote(cn));
			}
		}
		return fvc8::encodeFileWithTracks(all, tracks, out);
	}

	bool save() {
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			if (filename.empty()) return false;
			if (!encodeStoreContents(bytes)) return false;
			dirty = false;
			ChartSaver::queue(filename, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			dirty = true;
			return false;
		}
		return true;
	}

	bool saveAs(const char* path) {
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			if (!encodeStoreContents(bytes)) return false;
			dirty = false;
			ChartSaver::queue(path, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			dirty = true;
			return false;
		}
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			filename = path;
			loadedFromDisk = true;
		}
		return true;
	}
