
	static fvc8::Note fvc8FromChartNote(const ChartNote& cn) {
		fvc8::Note n;
		n.pos = cn.pos;
		n.dur = cn.dur;
		n.idx = cn.idx;
		n.type = chart_typeOf(cn);
		n.lane = chart_laneOf(cn);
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
		size_t total = 0;
		for (const auto& u : store.units) total += u.notes.size();
		all.reserve(total);
		for (const auto& u : store.units) {
			for (const ChartNote& cn : u.notes) all.push_back(fvc8FromChartNote(cn));
		}
		return fvc8::encodeFile(all, out);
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
