private:
	static bool pathHasDictionary(const std::filesystem::path& p) {
		std::error_code ec;
		return std::filesystem::exists(p / "dictionary.bin", ec) && !ec;
	}

	static bool regularFileExists(const std::filesystem::path& p) {
		std::error_code ec;
		return std::filesystem::exists(p, ec) && !ec && std::filesystem::is_regular_file(p, ec) && !ec;
	}

	bool loadFromChartDir(const std::string& dir) {
		std::vector<tfvc::Note> decoded;
		tfvc::ChartInfo info;
		if (!tfvc::decodeChartDir(dir, decoded, tfvc::kMaterializeDefault, &info)) return false;
		if (decoded.size() > (size_t)((std::numeric_limits<int64_t>::max)()))
			return false;
		std::vector<ChartNote> notes;
		notes.reserve(decoded.size());
		for (const tfvc::Note& n : decoded) {
			notes.push_back(packNote(n.pos, n.dur, n.idx, n.type(), n.lane()));
		}
		chart_router_reset();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		return store.adoptDecoded(std::move(notes));
	}

public:
	bool open(const char* path) {
		if (!path || !*path) return false;
		std::filesystem::path requested(path);
		std::filesystem::path chartDir;
		std::filesystem::path songDir;
		std::error_code ec;
		if (pathHasDictionary(requested)) {
			chartDir = requested;
			songDir = requested.parent_path();
		} else if (pathHasDictionary(requested / "chart")) {
			chartDir = requested / "chart";
			songDir = requested;
		} else if (requested.filename() == "chart") {
			chartDir = requested;
			songDir = requested.parent_path();
		} else {
			songDir = requested;
			chartDir = requested / "chart";
		}
		if (!pathHasDictionary(chartDir)) {
#ifndef CHART_FILE_NO_TRANSPILER
			const std::filesystem::path jsonPath = songDir / "chart.json";
			if (regularFileExists(jsonPath)) {
				std::string js = jsonPath.string();
				transpileJsonToFvc(js.c_str());
			}
#endif
		}
		if (!pathHasDictionary(chartDir)) return false;
		filename = chartDir.string();
		if (!loadFromChartDir(filename)) return false;
		loadedFromDisk = true;
		return true;
	}
