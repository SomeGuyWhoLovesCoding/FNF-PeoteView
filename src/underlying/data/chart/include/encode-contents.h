	static fvc8::Note fvc8FromChartNote(const ChartNote& cn) {
		fvc8::Note n;
		n.pos = cn.pos;
		n.dur = cn.dur;
		n.idx = cn.idx;
		n.kindLo = cn.kindLo;
		return n;
	}

	static tfvc::Note tfvcFromChartNote(const ChartNote& cn) {
		tfvc::Note n;
		n.pos = cn.pos;
		n.dur = cn.dur;
		n.idx = cn.idx;
		n.kindLo = cn.kindLo;
		return n;
	}

	bool encodeChartNotesToBytes(const std::vector<ChartNote>& notes, int targetFormat, std::vector<uint8_t>& out) {
		out.clear();
		if (targetFormat == 1) {
			std::vector<tfvc::Note> conv;
			conv.reserve(notes.size());
			for (const ChartNote& cn : notes) conv.push_back(tfvcFromChartNote(cn));
			return tfvc::encodeChartBytes(conv, tfvc::EncodeOptions(), out);
		}
		std::vector<fvc8::Note> conv;
		conv.reserve(notes.size());
		for (const ChartNote& cn : notes) conv.push_back(fvc8FromChartNote(cn));
		return fvc8::encodeFile(conv, out);
	}

	bool encodeNoteContents(const std::vector<ChartNote>& notes, std::vector<uint8_t>& out) {
		return encodeChartNotesToBytes(notes, 0, out);
	}

	bool encodeStoreContents(std::vector<uint8_t>& out) {
		out.clear();
		std::vector<ChartNote> all;
		size_t total = 0;
		for (const auto& u : store.units) total += u.notes.size();
		all.reserve(total);
		for (const auto& u : store.units)
			for (const ChartNote& cn : u.notes) all.push_back(cn);
		return encodeChartNotesToBytes(all, format, out);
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
		if (!path || !*path) return false;
		std::string target(path);
		int targetFormat = format;
		if (ends_with(target, ".tfvc")) targetFormat = 1;
		else if (ends_with(target, ".fvc")) targetFormat = 0;
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			std::vector<ChartNote> all;
			size_t total = 0;
			for (const auto& u : store.units) total += u.notes.size();
			all.reserve(total);
			for (const auto& u : store.units)
				for (const ChartNote& cn : u.notes) all.push_back(cn);
			if (!encodeChartNotesToBytes(all, targetFormat, bytes)) return false;
			dirty = false;
			ChartSaver::queue(target, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			dirty = true;
			return false;
		}
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			filename = target;
			format = targetFormat;
			loadedFromDisk = true;
		}
		return true;
	}
