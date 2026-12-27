// Part of the chart extern (class ChartFileReader in chart_file_core.cpp).
// Included inside the class body; do not include this file directly.
//
// convert-og.h — converts an original-game chart JSON (Psych Engine v1/v2 or
// V-Slice) into the FVC8 chart file and writes the song's header.txt and
// eventList.json beside it.

#ifndef CHART_FILE_NO_TRANSPILER
	void writeHeaderFile(const std::string& songDir, const rapidjson::Document& doc, int totalColumns) {
		std::string headerPath = songDir + "/header.txt";
		std::ifstream test(headerPath);
		if (test.good()) {
			test.close();
			return;
		}
		test.close();

		std::string title = "N/A";
		std::string artist = "N/A";
		std::string genre = "N/A";
		double speed = 1.0;
		double bpm = 100.0;
		std::string stage = "stage";
		std::string player1 = "dad";
		std::string player2 = "bf";
		std::string gf = "gf";

		if (doc.HasMember("song") && doc["song"].IsObject()) {
			const auto& song = doc["song"];
			if (song.HasMember("song") && song["song"].IsString()) title = song["song"].GetString();
			if (song.HasMember("bpm") && song["bpm"].IsNumber()) bpm = song["bpm"].GetDouble();
			if (song.HasMember("speed") && song["speed"].IsNumber()) speed = song["speed"].GetDouble();
			if (song.HasMember("player1") && song["player1"].IsString()) player1 = song["player1"].GetString();
			if (song.HasMember("player2") && song["player2"].IsString()) player2 = song["player2"].GetString();
			if (song.HasMember("gfVersion") && song["gfVersion"].IsString()) gf = song["gfVersion"].GetString();
			if (song.HasMember("stage") && song["stage"].IsString()) stage = song["stage"].GetString();
		}

		speed *= 0.45;

		std::ofstream out(headerPath);
		if (!out) return;
		out << "Title: " << title << "\n";
		out << "Artist: " << artist << "\n";
		out << "Genre: " << genre << "\n";
		out << "Speed: " << speed << "\n";
		out << "BPM: " << bpm << "\n";
		out << "Time Signature: 4/4\n";
		out << "Stage: " << stage << "\n";
		out << "Instrumental: " << songDir << "/Inst.ogg\n";
		std::ifstream voicesPlayer(songDir + "/Voices-Player.ogg");
		std::ifstream voicesOpponent(songDir + "/Voices-Opponent.ogg");
		bool useTwoVoiceFiles = false;
		if (voicesPlayer.good()) { voicesPlayer.close(); useTwoVoiceFiles = true; }
		if (voicesOpponent.good()) { voicesOpponent.close(); useTwoVoiceFiles = true; }
		if (useTwoVoiceFiles) {
			out << "Voices: " << songDir << "/Voices-Player.ogg, " << songDir << "/Voices-Opponent.ogg\n";
		}
		else {
			out << "Voices: " << songDir << "/Voices.ogg\n";
		}
		out << "Mania: " << totalColumns << "\n";
		out << "Difficulty: #8\n";
		out << "Game Over:\n";
		out << "Theme: vanilla\n";
		out << "BPM: " << bpm << "\n";
		out << "Characters:\n";
		out << player1 << ", enemy\n";
		out << "pos -700 300\n";
		out << "cam 0 45\n";
		out << gf << ", other\n";
		out << "pos -100 300\n";
		out << "cam 0 45\n";
		out << player2 << ", player\n";
		out << "pos 200 300\n";
		out << "cam 0 45";
		out.close();
	}

	void generateEventJson(const std::string& songDir, const rapidjson::Document& doc) {
		std::string eventsPath = songDir + "/eventList.json";
		std::ifstream test(eventsPath);
		if (test.good()) {
			test.close();
			return;
		}
		test.close();

		rapidjson::Document outDoc;
		outDoc.SetObject();
		rapidjson::Document::AllocatorType& allocator = outDoc.GetAllocator();
		rapidjson::Value eventsArray(rapidjson::kArrayType);

		if (doc.IsObject() && doc.HasMember("song") && doc["song"].IsObject()) {
			const auto& song = doc["song"];
			if (song.HasMember("events") && song["events"].IsArray()) {
				const auto& psychEvents = song["events"];
				for (auto& eventGroup : psychEvents.GetArray()) {
					if (!eventGroup.IsArray() || eventGroup.Size() < 2) continue;
					double time_ms = 0.0;
					if (eventGroup[0].IsNumber()) time_ms = eventGroup[0].GetDouble();
					if (!eventGroup[1].IsArray()) continue;
					for (auto& subEvent : eventGroup[1].GetArray()) {
						if (!subEvent.IsArray() || subEvent.Size() < 1) continue;
						std::string evName = subEvent[0].IsString() ? subEvent[0].GetString() : "";
						std::string val1 = "";
						std::string val2 = "";
						if (subEvent.Size() > 1 && subEvent[1].IsString()) val1 = subEvent[1].GetString();
						else if (subEvent.Size() > 1 && subEvent[1].IsNumber()) {
							val1 = subEvent[1].IsInt() ? std::to_string(subEvent[1].GetInt()) : std::to_string(subEvent[1].GetDouble());
						}
						if (subEvent.Size() > 2 && subEvent[2].IsString()) val2 = subEvent[2].GetString();
						else if (subEvent.Size() > 2 && subEvent[2].IsNumber()) {
							val2 = subEvent[2].IsInt() ? std::to_string(subEvent[2].GetInt()) : std::to_string(subEvent[2].GetDouble());
						}
						rapidjson::Value newEventObj(rapidjson::kObjectType);
						newEventObj.AddMember("evName", rapidjson::Value(evName.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("value1", rapidjson::Value(val1.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("value2", rapidjson::Value(val2.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("evTime", time_ms, allocator);
						eventsArray.PushBack(newEventObj, allocator);
					}
				}
			}

			if (song.HasMember("notes") && song["notes"].IsArray()) {
				for (auto& section : song["notes"].GetArray()) {
					if (!section.IsObject() || !section.HasMember("sectionNotes") || !section["sectionNotes"].IsArray()) continue;
					for (auto& note : section["sectionNotes"].GetArray()) {
						if (!note.IsArray() || note.Size() < 3) continue;
						if (note[1].IsNumber() && note[1].GetDouble() == -1.0) {
							double time_ms = note[0].IsNumber() ? note[0].GetDouble() : 0.0;
							std::string evName = note[2].IsString() ? note[2].GetString() : "";
							std::string val1 = (note.Size() > 3 && note[3].IsString()) ? note[3].GetString() : "";
							std::string val2 = (note.Size() > 4 && note[4].IsString()) ? note[4].GetString() : "";
							rapidjson::Value newEventObj(rapidjson::kObjectType);
							newEventObj.AddMember("evName", rapidjson::Value(evName.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("value1", rapidjson::Value(val1.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("value2", rapidjson::Value(val2.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("evTime", time_ms, allocator);
							eventsArray.PushBack(newEventObj, allocator);
						}
					}
				}
			}
		}

		size_t eventCount = eventsArray.Size();
		outDoc.AddMember("events", eventsArray, allocator);
		std::ofstream ofs(eventsPath);
		if (!ofs) return;
		rapidjson::OStreamWrapper osw(ofs);
		rapidjson::PrettyWriter<rapidjson::OStreamWrapper> writer(osw);
		outDoc.Accept(writer);
		ofs.close();
	}

	// writeNote: positions are the JSON ms values divided by 1000.0 (seconds,
	// exact double), durations stay in milliseconds (the JSON's own unit).
	// The FVC8 format preserves both losslessly.
	inline bool writeNote(ChartNote& outNote, double time_ms, int lane, double sustain_ms, bool mustHitSection, bool isPsychV1, bool isVSlice, int totalColumns) {
		if (lane < 0) return false;
		int strumline;
		if (isVSlice) {
			strumline = (lane >= totalColumns) ? 1 : 0;
		}
		else if (isPsychV1) {
			strumline = (lane < totalColumns) ? 1 : 0;
		}
		else {
			bool gottaHitNote = (lane < totalColumns) ? mustHitSection : !mustHitSection;
			strumline = gottaHitNote ? 1 : 0;
		}
		const int index = lane % totalColumns;
		const int type = strumline;
		const double pos = time_ms / 1000.0;             // exact seconds double
		const double dur = sustain_ms > 0.0 ? sustain_ms : 0.0; // milliseconds, clamp rule
		outNote = packNote(pos, dur, (uint32_t)index, (uint32_t)type, (uint32_t)strumline);
		return true;
	}

	void transpileJsonToFvc(const char* jsonPath) {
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

		std::string jsonStr(jsonPath);
		size_t lastSlash = jsonStr.find_last_of("/\\");
		std::string songDir = (lastSlash == std::string::npos) ? "." : jsonStr.substr(0, lastSlash);

		bool isVSlice = doc.HasMember("chart");
		bool isPsych = doc.HasMember("song");
		bool isPsychV1 = false;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("format") && song["format"].IsString()) {
				std::string fmt = song["format"].GetString();
				if (fmt.find("psych_v1") != std::string::npos) isPsychV1 = true;
			}
		}

		int ammo[] = { 4, 6, 7, 9 };
		int totalColumns = 4;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("mania") && song["mania"].IsInt()) totalColumns = song["mania"].GetInt();
		}
		else if (isVSlice) {
			if (doc.HasMember("mania") && doc["mania"].IsInt()) totalColumns = doc["mania"].GetInt();
		}
		if (totalColumns < 4) totalColumns = ammo[totalColumns];

		std::string fvcPath = std::string(jsonPath);
		size_t dot = fvcPath.find_last_of('.');
		if (dot != std::string::npos) fvcPath = fvcPath.substr(0, dot);
		fvcPath += ".fvc";

		std::ofstream out(fvcPath, std::ios::binary | std::ios::trunc);
		if (!out) {
			return;
		}

		std::vector<ChartNote> collected;
		size_t writeIndex = 0;
		ChartNote currentNote;

		if (isVSlice) {
			const auto& chart = doc["chart"];
			if (chart.HasMember("notes") && chart["notes"].IsObject()) {
				for (auto& diff : chart["notes"].GetObject()) {
					if (diff.value.IsArray()) {
						for (const auto& note : diff.value.GetArray()) {
							if (note.IsObject() && note.HasMember("t") && note.HasMember("d")) {
								double t = note["t"].GetDouble();
								int d = note["d"].GetInt();
								double l = note.HasMember("l") && note["l"].IsNumber() ? note["l"].GetDouble() : 0;
								if (writeNote(currentNote, t, d, l, true, false, true, totalColumns))
									collected.push_back(currentNote);
							}
						}
					}
				}
			}
		}
		else if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("notes") && song["notes"].IsArray()) {
				for (const auto& section : song["notes"].GetArray()) {
					if (section.IsObject() && section.HasMember("sectionNotes") && section["sectionNotes"].IsArray()) {
						bool mustHit = true;
						if (section.HasMember("mustHitSection") && section["mustHitSection"].IsBool())
							mustHit = section["mustHitSection"].GetBool();
						for (const auto& note : section["sectionNotes"].GetArray()) {
							if (note.IsArray() && note.Size() >= 3) {
								if (note[1].IsNumber() && note[1].GetInt() == -1) continue;
								double t = note[0].IsNumber() ? note[0].GetDouble() : 0.0;
								int lane = note[1].IsNumber() ? note[1].GetInt() : 0;
								double sustain = note[2].IsNumber() ? note[2].GetDouble() : 0.0;
								if (writeNote(currentNote, t, lane, sustain, mustHit, isPsychV1, false, totalColumns))
									collected.push_back(currentNote);
							}
						}
					}
				}
			}
		}

		radix_sort_notes_inplace(collected.data(), collected.size());
		writeIndex = collected.size();
		if (writeIndex == 0) {
			out.close();
			std::remove(fvcPath.c_str());
			return;
		}

		// FVC8 output: uncompressed incremental SoA, shards of up to 4096
		// notes (every note element is 8 bytes, 16 with a duration).
		{
			std::vector<uint8_t> file;
			if (!encodeNoteContents(collected, file)) return;
			out.write(reinterpret_cast<const char*>(file.data()), (std::streamsize)file.size());
		}
		out.close();

		writeHeaderFile(songDir, doc, totalColumns);

		std::string evtPath = songDir + "/events.json";
		std::ifstream ifs_(evtPath);
		if (!ifs_) {
			generateEventJson(songDir, doc);
		}
		else {
			rapidjson::IStreamWrapper jsw(ifs_);
			rapidjson::Document evtDoc;
			evtDoc.ParseStream(jsw);
			ifs_.close();
			if (evtDoc.HasParseError()) {
				return;
			}
			generateEventJson(songDir, evtDoc);
		}
		filename = fvcPath;
	}

#endif // CHART_FILE_NO_TRANSPILER
