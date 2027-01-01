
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

	/** Text for an event value: strings stay untouched, numbers use the shortest JSON form. */
	std::string eventValueString(const rapidjson::Value& value) {
		if (value.IsString())
			return std::string(value.GetString(), value.GetStringLength());
		if (value.IsNumber() || value.IsBool()) {
			// rapidjson writes the shortest text that parses back to the same
			// number, so values like Screen Shake durations in floating-point
			// seconds round-trip exactly.
			rapidjson::StringBuffer sb;
			rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
			value.Accept(writer);
			return std::string(sb.GetString(), sb.GetSize());
		}
		return "";
	}

	void appendEventObject(const rapidjson::Value& evNameValue, const rapidjson::Value* value1, const rapidjson::Value* value2,
		double time_ms, rapidjson::Value& eventsArray, rapidjson::Document::AllocatorType& allocator) {
		if (!evNameValue.IsString())
			return;
		std::string evName = evNameValue.GetString();
		std::string val1 = value1 != nullptr ? eventValueString(*value1) : "";
		std::string val2 = value2 != nullptr ? eventValueString(*value2) : "";
		rapidjson::Value newEventObj(rapidjson::kObjectType);
		newEventObj.AddMember("evName", rapidjson::Value(evName.c_str(), (rapidjson::SizeType)evName.size(), allocator).Move(), allocator);
		newEventObj.AddMember("value1", rapidjson::Value(val1.c_str(), (rapidjson::SizeType)val1.size(), allocator).Move(), allocator);
		newEventObj.AddMember("value2", rapidjson::Value(val2.c_str(), (rapidjson::SizeType)val2.size(), allocator).Move(), allocator);
		newEventObj.AddMember("evTime", time_ms, allocator);
		eventsArray.PushBack(newEventObj, allocator);
	}

	void appendFlatEventObject(const rapidjson::Value& entry, double fallbackTimeMs,
		rapidjson::Value& eventsArray, rapidjson::Document::AllocatorType& allocator) {
		if (!entry.IsObject())
			return;
		double time_ms = fallbackTimeMs;
		if (entry.HasMember("t") && entry["t"].IsNumber()) time_ms = entry["t"].GetDouble();
		else if (entry.HasMember("time") && entry["time"].IsNumber()) time_ms = entry["time"].GetDouble();
		else if (entry.HasMember("strumTime") && entry["strumTime"].IsNumber()) time_ms = entry["strumTime"].GetDouble();

		const rapidjson::Value* nameValue = nullptr;
		if (entry.HasMember("name") && entry["name"].IsString()) nameValue = &entry["name"];
		else if (entry.HasMember("event") && entry["event"].IsString()) nameValue = &entry["event"];
		if (nameValue == nullptr)
			return;

		const rapidjson::Value* val1 = nullptr;
		const rapidjson::Value* val2 = nullptr;
		if (entry.HasMember("values") && entry["values"].IsArray()) {
			const auto& values = entry["values"];
			if (values.Size() > 0) val1 = &values[0];
			if (values.Size() > 1) val2 = &values[1];
		} else if (entry.HasMember("v1") || entry.HasMember("v2")) {
			if (entry.HasMember("v1")) val1 = &entry["v1"];
			if (entry.HasMember("v2")) val2 = &entry["v2"];
		} else if (entry.HasMember("value1") || entry.HasMember("value2")) {
			if (entry.HasMember("value1")) val1 = &entry["value1"];
			if (entry.HasMember("value2")) val2 = &entry["value2"];
		} else if (entry.HasMember("v") && entry["v"].IsObject()) {
			const auto& v = entry["v"];
			if (v.HasMember("value1")) val1 = &v["value1"];
			else if (v.HasMember("val1")) val1 = &v["val1"];
			if (v.HasMember("value2")) val2 = &v["value2"];
			else if (v.HasMember("val2")) val2 = &v["val2"];
		} else if (entry.HasMember("v") && entry["v"].IsArray()) {
			const auto& v = entry["v"];
			if (v.Size() > 0) val1 = &v[0];
			if (v.Size() > 1) val2 = &v[1];
		}
		appendEventObject(*nameValue, val1, val2, time_ms, eventsArray, allocator);
	}

	void appendPsychEventsArray(const rapidjson::Value& psychEvents, rapidjson::Value& eventsArray,
		rapidjson::Document::AllocatorType& allocator) {
		if (!psychEvents.IsArray())
			return;
		for (rapidjson::SizeType i = 0; i < psychEvents.Size(); i++) {
			const rapidjson::Value& eventGroup = psychEvents[i];
			if (eventGroup.IsObject()) {
				appendFlatEventObject(eventGroup, 0.0, eventsArray, allocator);
				continue;
			}
			if (!eventGroup.IsArray() || eventGroup.Size() < 2)
				continue;
			double time_ms = eventGroup[0].IsNumber() ? eventGroup[0].GetDouble() : 0.0;
			const rapidjson::Value& packed = eventGroup[1];
			if (packed.IsArray()) {
				for (rapidjson::SizeType j = 0; j < packed.Size(); j++) {
					const rapidjson::Value& subEvent = packed[j];
					if (subEvent.IsArray()) {
						if (subEvent.Size() < 1)
							continue;
						appendEventObject(subEvent[0], subEvent.Size() > 1 ? &subEvent[1] : nullptr,
							subEvent.Size() > 2 ? &subEvent[2] : nullptr, time_ms, eventsArray, allocator);
					} else if (subEvent.IsObject()) {
						appendFlatEventObject(subEvent, time_ms, eventsArray, allocator);
					}
				}
			} else if (packed.IsString()) {
				appendEventObject(packed, eventGroup.Size() > 2 ? &eventGroup[2] : nullptr,
					eventGroup.Size() > 3 ? &eventGroup[3] : nullptr, time_ms, eventsArray, allocator);
			}
		}
	}

	void appendPsychEventNotes(const rapidjson::Value& notes, rapidjson::Value& eventsArray,
		rapidjson::Document::AllocatorType& allocator) {
		if (!notes.IsArray())
			return;
		for (rapidjson::SizeType s = 0; s < notes.Size(); s++) {
			const rapidjson::Value& section = notes[s];
			if (!section.IsObject() || !section.HasMember("sectionNotes") || !section["sectionNotes"].IsArray())
				continue;
			const rapidjson::Value& sectionNotes = section["sectionNotes"];
			for (rapidjson::SizeType n = 0; n < sectionNotes.Size(); n++) {
				const rapidjson::Value& note = sectionNotes[n];
				if (!note.IsArray() || note.Size() < 3)
					continue;
				if (!note[1].IsNumber() || note[1].GetDouble() != -1.0)
					continue;
				double time_ms = note[0].IsNumber() ? note[0].GetDouble() : 0.0;
				appendEventObject(note[2], note.Size() > 3 ? &note[3] : nullptr,
					note.Size() > 4 ? &note[4] : nullptr, time_ms, eventsArray, allocator);
			}
		}
	}

	/** Reads events from a Psych chart or events.json document.
		Supports legacy `{ song: { events, notes } }`, modern `{ events, format }`,
		a bare array, and psych_v2 flat event objects. */
	void appendDocumentEvents(const rapidjson::Value& doc, rapidjson::Value& eventsArray,
		rapidjson::Document::AllocatorType& allocator, bool includeNoteEvents) {
		if (doc.IsArray()) {
			appendPsychEventsArray(doc, eventsArray, allocator);
			return;
		}
		if (!doc.IsObject())
			return;
		if (doc.HasMember("song") && doc["song"].IsObject()) {
			const auto& song = doc["song"];
			if (song.HasMember("events"))
				appendPsychEventsArray(song["events"], eventsArray, allocator);
			if (includeNoteEvents && song.HasMember("notes"))
				appendPsychEventNotes(song["notes"], eventsArray, allocator);
		}
		if (doc.HasMember("events"))
			appendPsychEventsArray(doc["events"], eventsArray, allocator);
		if (includeNoteEvents && doc.HasMember("notes"))
			appendPsychEventNotes(doc["notes"], eventsArray, allocator);
	}

	bool writeEventList(const std::string& songDir, const rapidjson::Value* chartDoc, const rapidjson::Value* eventsDoc) {
		std::string eventsPath = songDir + "/eventList.json";
		std::ifstream test(eventsPath);
		if (test.good()) {
			test.close();
			return false;
		}
		test.close();

		rapidjson::Document outDoc;
		outDoc.SetObject();
		rapidjson::Document::AllocatorType& allocator = outDoc.GetAllocator();
		rapidjson::Value eventsArray(rapidjson::kArrayType);
		if (chartDoc != nullptr)
			appendDocumentEvents(*chartDoc, eventsArray, allocator, true);
		if (eventsDoc != nullptr)
			appendDocumentEvents(*eventsDoc, eventsArray, allocator, true);
		outDoc.AddMember("events", eventsArray, allocator);
		std::ofstream ofs(eventsPath);
		if (!ofs) return false;
		rapidjson::OStreamWrapper osw(ofs);
		rapidjson::PrettyWriter<rapidjson::OStreamWrapper> writer(osw);
		outDoc.Accept(writer);
		ofs.close();
		return true;
	}

	void generateEventJson(const std::string& songDir, const rapidjson::Document& doc) {
		rapidjson::Document evtDoc;
		const rapidjson::Document* evtPtr = nullptr;
		std::ifstream evtIn(songDir + "/events.json");
		if (evtIn) {
			rapidjson::IStreamWrapper evtWrap(evtIn);
			evtDoc.ParseStream(evtWrap);
			evtIn.close();
			if (!evtDoc.HasParseError())
				evtPtr = &evtDoc;
		}
		writeEventList(songDir, &doc, evtPtr);
	}

	/** Converts a standalone events.json when no eventList.json exists yet. */
	void generateEventJsonFromDir(const std::string& songDir) {
		std::string eventsPath = songDir + "/eventList.json";
		std::ifstream existing(eventsPath);
		if (existing.good()) {
			existing.close();
			return;
		}
		existing.close();

		std::ifstream evtIn(songDir + "/events.json");
		if (!evtIn)
			return;
		rapidjson::Document evtDoc;
		rapidjson::IStreamWrapper evtWrap(evtIn);
		evtDoc.ParseStream(evtWrap);
		evtIn.close();
		if (evtDoc.HasParseError())
			return;

		rapidjson::Document chartDoc;
		const rapidjson::Document* chartPtr = nullptr;
		std::ifstream chartIn(songDir + "/chart.json");
		if (chartIn) {
			rapidjson::IStreamWrapper chartWrap(chartIn);
			chartDoc.ParseStream(chartWrap);
			chartIn.close();
			if (!chartDoc.HasParseError())
				chartPtr = &chartDoc;
		}
		writeEventList(songDir, chartPtr, &evtDoc);
	}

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
		const double pos = time_ms / 1000.0;
		const double dur = sustain_ms > 0.0 ? sustain_ms : 0.0;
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
		if (collected.empty()) {
			out.close();
			std::remove(fvcPath.c_str());
			return;
		}

		{
			std::vector<uint8_t> file;
			if (!encodeNoteContents(collected, file)) return;
			out.write(reinterpret_cast<const char*>(file.data()), (std::streamsize)file.size());
		}
		out.close();

		writeHeaderFile(songDir, doc, totalColumns);

		generateEventJson(songDir, doc);
		filename = fvcPath;
	}

#endif
