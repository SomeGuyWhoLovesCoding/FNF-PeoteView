private:
	static std::string pathParentDir(const std::string& p) {
		const size_t slash = p.find_last_of("/\\");
		return slash == std::string::npos ? std::string(".") : p.substr(0, slash);
	}

	static std::string pathReplaceExtension(const std::string& p, const std::string& ext) {
		const size_t slash = p.find_last_of("/\\");
		const size_t dot = p.find_last_of('.');
		if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
			return p + ext;
		return p.substr(0, dot) + ext;
	}

	static bool pathIsRegularFile(const std::string& p) {
		if (p.empty()) return false;
		std::ifstream in(p, std::ios::binary);
		return in.good();
	}

	bool loadFromFvcFile(const std::string& path) {
		std::ifstream in(path.c_str(), std::ios::binary | std::ios::ate);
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
		std::vector<uint64_t> extras;
		notes.reserve(decoded.size());
		extras.reserve(decoded.size());
		for (const fvc8::Note& n : decoded) {
			const ChartNote cn = packNote(n.pos, n.dur, n.idx, n.type(), n.lane());
			if (!notes.empty() && notes.back().pos == cn.pos && notes.back().dur == cn.dur
					&& notes.back().idx == cn.idx && notes.back().kindLo == cn.kindLo) {
				++extras.back();
				continue;
			}
			notes.push_back(cn);
			extras.push_back(0ull);
		}
		chart_router_reset();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (!store.adoptDecoded(std::move(notes), std::move(extras))) return false;
		format = 0;
		return true;
	}

	bool loadFromTfvcFile(const std::string& path) {
		std::vector<tfvc::Note> decoded;
		std::vector<uint64_t> extraCounts;
		tfvc::ChartInfo info;
		if (!tfvc::decodeChartFileCounted(path, decoded, extraCounts, tfvc::kCompactStackThreshold, tfvc::kMaterializeDefault, &info)) return false;
		if (decoded.size() > (size_t)((std::numeric_limits<int64_t>::max)())) return false;
		if (extraCounts.size() != decoded.size()) return false;
		std::vector<ChartNote> notes;
		notes.reserve(decoded.size());
		for (const tfvc::Note& n : decoded) {
			notes.push_back(packNote(n.pos, n.dur, n.idx, n.type(), n.lane()));
		}
		chart_router_reset();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (!store.adoptDecoded(std::move(notes), std::move(extraCounts))) return false;
		format = 1;
		return true;
	}

	static bool fvcFileIsCurrent(const std::string& path) {
		std::ifstream in(path.c_str(), std::ios::binary);
		char head[18] = { 0 };
		if (!in.read(head, 18) || in.gcount() != 18) return false;
		if (std::memcmp(head, fvc8::kMagic, 16) != 0) return false;
		uint16_t ver = 0;
		std::memcpy(&ver, head + 16, 2);
		return ver == fvc8::kVersion;
	}

public:
	bool open(const char* path) {
		if (!path || !*path) return false;
		std::string pathStr(path);
		const bool explicitFvc = ends_with(pathStr, ".fvc");
		const bool explicitTfvc = ends_with(pathStr, ".tfvc");
		if (explicitFvc || explicitTfvc) {
			filename = pathStr;
			format = explicitTfvc ? 1 : 0;
			const std::string songDir = pathParentDir(pathStr);
			const std::string headerPath = songDir + "/header.txt";
			const std::string jsonPath = pathReplaceExtension(pathStr, ".json");
#ifndef CHART_FILE_NO_TRANSPILER
			if (!pathIsRegularFile(headerPath) && pathIsRegularFile(jsonPath))
				generateHeaderOnly(jsonPath.c_str(), songDir);
#endif
		} else {
			std::string songDir;
			std::string jsonPath;
			if (ends_with(pathStr, ".json")) {
				jsonPath = pathStr;
				songDir = pathParentDir(pathStr);
			} else {
				songDir = pathStr;
				while (songDir.size() > 1 && (songDir.back() == '/' || songDir.back() == '\\'))
					songDir.pop_back();
				jsonPath = songDir + "/chart.json";
			}
			const std::string tfvcPath = songDir + "/chart.tfvc";
			const std::string fvcPath = songDir + "/chart.fvc";
			const std::string headerPath = songDir + "/header.txt";
			format = 0;
			if (pathIsRegularFile(tfvcPath)) {
				filename = tfvcPath;
				format = 1;
			} else if (pathIsRegularFile(fvcPath) && fvcFileIsCurrent(fvcPath)) {
				filename = fvcPath;
				format = 0;
			} else {
#ifndef CHART_FILE_NO_TRANSPILER
				if (!pathIsRegularFile(jsonPath)) return false;
				format = 0;
				transpileJsonToFvc(jsonPath.c_str());
				if (filename.empty()) return false;
#else
				return false;
#endif
			}
#ifndef CHART_FILE_NO_TRANSPILER
			if (!pathIsRegularFile(headerPath) && pathIsRegularFile(jsonPath))
				generateHeaderOnly(jsonPath.c_str(), songDir);
#endif
		}
		bool ok = format == 1 ? loadFromTfvcFile(filename) : loadFromFvcFile(filename);
		if (!ok && format == 0) {
#ifndef CHART_FILE_NO_TRANSPILER
			const std::string jsonPath = pathReplaceExtension(filename, ".json");
			if (pathIsRegularFile(jsonPath)) {
				format = 0;
				transpileJsonToFvc(jsonPath.c_str());
				if (filename.empty()) return false;
				ok = loadFromFvcFile(filename);
			}
#endif
		}
		if (!ok) return false;
		loadedFromDisk = true;
		return true;
	}
