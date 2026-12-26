// Part of the chart extern (class ChartFileReader in chart_file_core.cpp).
// Included inside the class body; do not include this file directly.
//
// encode-contents.h — encodes the live chart contents as an FVC8 file and
// saves them through the deferred writer.

	// ChartNote -> FVC8 note adapter (the codec itself lives in chart_format.h).
	static fvc8::Note fvc8FromChartNote(const ChartNote& cn) {
		fvc8::Note n;
		n.pos = cn.pos;
		n.dur = cn.dur;
		n.idx = cn.idx;
		n.type = chart_typeOf(cn);
		n.lane = chart_laneOf(cn);
		return n;
	}

	// Encodes a flat note list as the contents of an FVC8 file.
	static bool encodeNoteContents(const std::vector<ChartNote>& notes, std::vector<uint8_t>& out) {
		std::vector<fvc8::Note> conv;
		conv.reserve(notes.size());
		for (const ChartNote& cn : notes) conv.push_back(fvc8FromChartNote(cn));
		return fvc8::encodeFile(conv, out);
	}

	// Encodes every note in the live store as an FVC8 file image (exact doubles,
	// pure float64 note elements + the shard increment markers).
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
		// v3.8.3 DEFERRED SAVE: snapshot the store to bytes under the
		// lock, hand them to the background writer, and DRAIN before
		// returning — an explicit save's contract is "the bytes are on
		// disk when true comes back" (the editor's CTRL+S plays its
		// confirmation sound on that true). The snapshot itself is the
		// cheap part; the encode+write runs on the writer thread while
		// THIS thread is free to drain without holding the store lock.
		// The automatic paths that nobody waits on (the destructor's
		// final save, LRU closes) queue and return immediately — that
		// is where the deferral pays.
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			if (filename.empty()) return false;
			if (!encodeStoreContents(bytes)) return false;
			// The snapshot covers everything up to now. An edit during the
			// drain sets dirty again and is NOT cleared on success.
			dirty = false;
			ChartSaver::queue(filename, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			// A failed write keeps the chart dirty so the next save (or the
			// destructor) retries.
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			dirty = true;
			return false;
		}
		return true;
	}

	bool saveAs(const char* path) {
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			if (!encodeStoreContents(bytes)) return false;
			dirty = false;
			ChartSaver::queue(path, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			dirty = true;
			return false;
		}
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			filename = path;
			loadedFromDisk = true;
		}
		return true;
	}
