
private:
	bool loadFromFvc(const char* path) {
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (!in) return false;
		const std::streamsize fileSize = in.tellg();
		if (fileSize < 4) return false;
		in.seekg(0, std::ios::beg);
		std::vector<uint8_t> bytes((size_t)fileSize);
		in.read(reinterpret_cast<char*>(bytes.data()), fileSize);
		if (in.gcount() != fileSize) return false;
		in.close();

		if (std::memcmp(bytes.data(), "FVC8", 4) != 0) return false;
		std::vector<fvc8::Note> decoded;
		std::vector<fvc8::SpamTrack> tracks;
		if (!fvc8::decodeFileCompact(bytes.data(), bytes.size(), decoded, tracks)) return false;
		std::vector<ChartNote> notes;
		notes.reserve(decoded.size());
		for (const fvc8::Note& n : decoded) {
			notes.push_back(packNote(n.pos, n.dur, n.idx, n.type(), n.lane()));
		}
		chart_router_reset();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (!editorMode) {
			return store.adoptChart(std::move(notes), tracks);
		}
		// The editor keeps spam markers as compact editor objects so its note
		// list, selection, and note stream never expand a marker.
		std::vector<fvc8::SpamTrack> none;
		if (!store.adoptChart(std::move(notes), none)) return false;
		editorMarkers.clear();
		nextEditorMarkerId = 1;
		for (const fvc8::SpamTrack& t : tracks) {
			EditorMarker m;
			m.id = nextEditorMarkerId++;
			m.track = t;
			editorMarkers.push_back(m);
		}
		edMarkerSort(editorMarkers);
		return true;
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
				bool fvcIsCurrent = false;
				{
					std::ifstream fvcHead(fvcPath, std::ios::binary);
					char head[18] = { 0 };
					if (fvcHead.read(head, 18) && fvcHead.gcount() == 18) {
						const unsigned char ver16lo = (unsigned char)head[16];
						const unsigned char ver16hi = (unsigned char)head[17];
						const unsigned char ver4lo = (unsigned char)head[4];
						const unsigned char ver4hi = (unsigned char)head[5];
						if (std::memcmp(head, fvc8::kMagic, 16) == 0) {
							fvcIsCurrent = (ver16lo == (unsigned char)(fvc8::kVersion & 0xFF)
								&& ver16hi == (unsigned char)((fvc8::kVersion >> 8) & 0xFF));
						} else if (std::memcmp(head, "FVC8-SOA-SHARD12", 16) == 0) {
							fvcIsCurrent = (ver16lo == 12 && ver16hi == 0);
						} else if (std::memcmp(head, "FVC8", 4) == 0) {
							fvcIsCurrent = (ver4lo == 11 && ver4hi == 0);
						}
					}
					fvcHead.close();
				}
				if (fvcIsCurrent) {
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
