	bool ends_with(const std::string& str, const std::string& suffix) {
		if (suffix.size() > str.size()) return false;
		return str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
	}

#ifndef CHART_FILE_NO_TRANSPILER
	void generateHeaderOnly(const char* jsonPath, const std::string& songDir) {
		std::ifstream ifs(jsonPath);
		if (!ifs) {
			return;
		}
		rapidjson::IStreamWrapper isw(ifs);
		rapidjson::Document doc;
		doc.ParseStream(isw);
		ifs.close();
		if (doc.HasParseError()) {
			return;
		}
		bool isPsych = doc.HasMember("song");
		bool isVSlice = doc.HasMember("chart");
		int ammo[] = { 4, 6, 7, 9 };
		int totalColumns = 4;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("mania") && song["mania"].IsInt()) totalColumns = song["mania"].GetInt();
		}
		else if (isVSlice) {
			if (doc.HasMember("mania") && doc["mania"].IsInt()) totalColumns = doc["mania"].GetInt();
		}
		if (totalColumns < 4) totalColumns = ammo[0];
		writeHeaderFile(songDir, doc, totalColumns);
		generateEventJson(songDir, doc);
	}
#endif

public:
	void createNew(const char* path, int64_t initialCapacity = 4096) {
		(void)initialCapacity;
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			store.clear();
			filename = path;
			format = ends_with(filename, ".tfvc") ? 1 : 0;
			dirty = false;
			loadedFromDisk = true;
			std::vector<ChartNote> empty;
			encodeChartNotesToBytes(empty, format, bytes);
		}
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		if (!bytes.empty())
			file.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
	}
