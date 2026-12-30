// Dummy API clone of formats/funkin-view-vibe/encode-contents.h.
	static fvc8::Note fvc8FromChartNote(const ChartNote& cn) {
		(void)cn;
		return fvc8::Note();
	}

	static bool encodeNoteContents(const std::vector<ChartNote>& notes, std::vector<uint8_t>& out) {
		(void)notes;
		(void)out;
		return false;
	}

	bool encodeStoreContents(std::vector<uint8_t>& out) {
		(void)out;
		return false;
	}

	bool save() {
		return false;
	}

	bool saveAs(const char* path) {
		(void)path;
		return false;
	}
