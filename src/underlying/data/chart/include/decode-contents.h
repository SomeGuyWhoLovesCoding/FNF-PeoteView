// Part of the chart extern (class ChartFileReader in chart_file_core.cpp).
// Included inside the class body; do not include this file directly.
//
// decode-contents.h — decodes chart contents into the live store: opens the
// chart file, resolves it against its JSON source, and loads the FVC8 bytes.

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

		// FVC8 is the only chart format: uncompressed 64-bit-float note
		// elements plus the shard increment markers. Anything else is rejected
		// (a JSON source beside it is re-transpiled by open()).
		if (std::memcmp(bytes.data(), "FVC8", 4) != 0) return false;
		std::vector<fvc8::Note> decoded;
		if (!fvc8::decodeFile(bytes.data(), bytes.size(), decoded)) return false;
		std::vector<ChartNote> notes;
		notes.reserve(decoded.size());
		for (const fvc8::Note& n : decoded) {
			notes.push_back(packNote(n.pos, n.dur, n.idx, n.type, n.lane));
		}
		chart_router_reset();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		return store.adoptDecoded(std::move(notes));
	}

public:
	bool open(const char* path) {
		std::string pathStr(path);
		size_t lastSlash = pathStr.find_last_of("/\\");
		std::string songDir = (lastSlash == std::string::npos) ? "." : pathStr.substr(0, lastSlash);

#ifdef CHART_FILE_NO_TRANSPILER
		if (!ends_with_fvc(pathStr)) {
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
				else {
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
					char magic[4] = { 0, 0, 0, 0 };
					if (fvcHead.read(magic, 4) && fvcHead.gcount() == 4) {
						if (std::memcmp(magic, "FVC8", 4) == 0) {
							unsigned char ver[2] = { 0, 0 };
							if (fvcHead.read(reinterpret_cast<char*>(ver), 2) && fvcHead.gcount() == 2)
								fvcIsCurrent = (ver[0] == (unsigned char)(fvc8::kVersion & 0xFF)
									&& ver[1] == (unsigned char)((fvc8::kVersion >> 8) & 0xFF));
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
			// A stale or damaged cache beside its JSON source is rebuilt.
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
