private:
	bool loadFromFvc(const char* path) {
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (!in) return false;
		const std::streamsize fileSize = in.tellg();
		if (fileSize < (std::streamsize)fvc8::kHeaderBytes) return false;
		in.seekg(0, std::ios::beg);
		std::vector<uint8_t> bytes((size_t)fileSize);
		in.read(reinterpret_cast<char*>(bytes.data()), fileSize);
		if (in.gcount() != fileSize) return false;
		in.close();
		std::vector<fvc8::Note> decoded;
		if (!fvc8::decodeFile(bytes.data(), bytes.size(), decoded)) return false;
		std::vector<ChartNote> notes;
		notes.reserve(decoded.size());
		for (const fvc8::Note& n : decoded) {
			notes.push_back(packNote(n.pos, n.dur, n.idx, n.type(), n.lane()));
		}
		chart_router_reset();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		return store.adoptDecoded(std::move(notes));
	}

	static bool fileIsCurrent(const std::string& path) {
		std::ifstream in(path, std::ios::binary);
		char head[18] = { 0 };
		if (!in.read(head, 18) || in.gcount() != 18) return false;
		if (std::memcmp(head, fvc8::kMagic, 16) != 0) return false;
		uint16_t ver = 0;
		std::memcpy(&ver, head + 16, 2);
		return ver == fvc8::kVersion;
	}

public:
	bool open(const char* path) {
		std::string pathStr(path);
		size_t lastSlash = pathStr.find_last_of("/\\");
		std::string songDir = (lastSlash == std::string::npos) ? "." : pathStr.substr(0, lastSlash);

#ifdef CHART_FILE_NO_TRANSPILER
		if (!ends_with(pathStr, ".fvc")) {
			return false;
		}
		filename = pathStr;
#else
		std::string headerPath = songDir + "/header.txt";
		std::ifstream headerTest(headerPath);
		bool headerExists = headerTest.good();
		headerTest.close();

		if (ends_with(pathStr, ".fvc")) {
			filename = pathStr;
			if (!headerExists) {
				std::string jsonPath = pathStr.substr(0, pathStr.length() - 4) + ".json";
				std::ifstream jsonTest(jsonPath);
				bool jsonExists = jsonTest.good();
				jsonTest.close();
				if (jsonExists) {
					generateHeaderOnly(jsonPath.c_str(), songDir);
				}
			}
		}
		else {
			std::string fvcPath = pathStr.substr(0, pathStr.length() - 5) + ".fvc";
			std::ifstream fvcTest(fvcPath);
			bool fvcExists = fvcTest.good();
			fvcTest.close();
			if (fvcExists) {
				if (fileIsCurrent(fvcPath)) {
					filename = fvcPath;
				}
				else {
					transpileJsonToFvc(pathStr.c_str());
				}
				if (!headerExists) generateHeaderOnly(pathStr.c_str(), songDir);
			}
			else {
				transpileJsonToFvc(pathStr.c_str());
			}
		}
		generateEventJsonFromDir(songDir);
#endif

		if (!loadFromFvc(filename.c_str())) {
#ifndef CHART_FILE_NO_TRANSPILER
			if (ends_with(filename, ".fvc")) {
				const std::string jsonPath = filename.substr(0, filename.length() - 4) + ".json";
				std::ifstream jsonTest(jsonPath);
				const bool jsonExists = jsonTest.good();
				jsonTest.close();
				if (jsonExists) {
					transpileJsonToFvc(jsonPath.c_str());
					if (!loadFromFvc(filename.c_str())) return false;
				}
				else return false;
			}
			else return false;
#else
			return false;
#endif
		}
		loadedFromDisk = true;
		return true;
	}
