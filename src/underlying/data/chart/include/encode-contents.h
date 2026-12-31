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

	bool encodeChartNotesCountedToBytes(const std::vector<ChartNote>& notes,
			const std::vector<uint64_t>& extras, int targetFormat, std::vector<uint8_t>& out) {
		out.clear();
		const bool haveExtras = extras.size() == notes.size();
		if (targetFormat == 1) {
			std::vector<tfvc::CountedNote> conv;
			conv.reserve(notes.size());
			for (size_t i = 0; i < notes.size(); ++i) {
				tfvc::CountedNote cn;
				cn.note = tfvcFromChartNote(notes[i]);
				cn.extra = haveExtras ? extras[i] : 0ull;
				conv.push_back(cn);
			}
			return tfvc::encodeChartBytesCounted(conv, tfvc::EncodeOptions(), out);
		}
		const uint64_t limit = 5000000ull;
		uint64_t total = 0ull;
		for (size_t i = 0; i < notes.size(); ++i) {
			const uint64_t extra = haveExtras ? extras[i] : 0ull;
			if (extra >= limit || extra + 1ull > limit - total) return false;
			total += extra + 1ull;
		}
		std::vector<fvc8::Note> conv;
		conv.reserve((size_t)total);
		for (size_t i = 0; i < notes.size(); ++i) {
			const fvc8::Note n = fvc8FromChartNote(notes[i]);
			const uint64_t repeat = (haveExtras ? extras[i] : 0ull) + 1ull;
			for (uint64_t k = 0; k < repeat; ++k) conv.push_back(n);
		}
		return fvc8::encodeFile(conv, out);
	}

	bool encodeChartNotesToBytes(const std::vector<ChartNote>& notes, int targetFormat, std::vector<uint8_t>& out) {
		static const std::vector<uint64_t> noExtras;
		return encodeChartNotesCountedToBytes(notes, noExtras, targetFormat, out);
	}

	bool encodeNoteContents(const std::vector<ChartNote>& notes, std::vector<uint8_t>& out) {
		return encodeChartNotesToBytes(notes, 0, out);
	}

	bool encodeStoreContents(std::vector<uint8_t>& out) {
		out.clear();
		std::vector<ChartNote> all;
		std::vector<uint64_t> extras;
		store.collectAll(all, extras);
		return encodeChartNotesCountedToBytes(all, extras, format, out);
	}

	bool encodeStoreForSave(std::vector<uint8_t>& bytes, std::string& target, bool& switched) {
		switched = false;
		target = filename;
		if (encodeStoreContents(bytes)) return true;
		if (format != 0) return false;
		std::vector<ChartNote> all;
		std::vector<uint64_t> extras;
		store.collectAll(all, extras);
		if (!encodeChartNotesCountedToBytes(all, extras, 1, bytes)) return false;
		std::filesystem::path src(filename);
		std::string stem = src.stem().string();
		if (stem.empty()) stem = "chart";
		std::filesystem::path tp = src.parent_path().empty()
			? std::filesystem::path(stem + ".tfvc")
			: (src.parent_path() / (stem + ".tfvc"));
		target = tp.string();
		switched = true;
		return true;
	}

	bool save() {
		std::vector<uint8_t> bytes;
		std::string target;
		bool switched = false;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			if (filename.empty()) return false;
			if (!encodeStoreForSave(bytes, target, switched)) return false;
			dirty = false;
			ChartSaver::queue(target, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			dirty = true;
			return false;
		}
		if (switched) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			const std::string oldPath = filename;
			filename = target;
			format = 1;
			loadedFromDisk = true;
			if (oldPath != target && ends_with(oldPath, ".fvc")) {
				std::error_code ec;
				std::filesystem::remove(oldPath, ec);
			}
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
			std::vector<uint64_t> extras;
			store.collectAll(all, extras);
			if (!encodeChartNotesCountedToBytes(all, extras, targetFormat, bytes)) return false;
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
