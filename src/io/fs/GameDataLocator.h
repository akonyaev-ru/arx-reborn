/*
 * Copyright 2026 Arx Reborn Team
 *
 * This file is part of Arx Reborn (based on Arx Libertatis).
 *
 * Arx Reborn is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Arx Reborn is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Arx Reborn.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef ARX_IO_FS_GAMEDATALOCATOR_H
#define ARX_IO_FS_GAMEDATALOCATOR_H

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "io/fs/FilePath.h"
#include "io/fs/Filesystem.h"

namespace fs {

struct ArxDataValidation {
	bool valid = false;
	bool hasDataPak = false;
	bool hasSfxPak = false;
	bool hasLocPak = false;
	bool hasSpeechPak = false;
	bool hasUnpackedDirs = false;
	std::vector<std::string> missingFiles;
};

inline std::string toAsciiLowerLocator(std::string_view input) {
	std::string out;
	out.reserve(input.size());
	for(char ch : input) {
		out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return out;
}

inline std::string unescapeVdfPath(std::string_view raw) {
	std::string out;
	out.reserve(raw.size());
	for(size_t i = 0; i < raw.size(); ++i) {
		if(raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\\') {
			out.push_back('/');
			++i;
		} else if(raw[i] == '\\') {
			out.push_back('/');
		} else {
			out.push_back(raw[i]);
		}
	}
	while(out.size() > 1 && out.back() == '/') {
		if(out.size() == 3 && out[1] == ':') {
			break;
		}
		out.pop_back();
	}
	return out;
}

/*!
 * Parses Steam's libraryfolders.vdf (both modern "path" entries and legacy numbered keys)
 * and returns normalized unique library root paths.
 */
inline std::vector<std::string> parseSteamLibraryFoldersVdf(std::string_view content) {
	std::vector<std::string> libs;
	auto addUnique = [&](std::string candidate) {
		if(candidate.empty()) {
			return;
		}
		if(std::find(libs.begin(), libs.end(), candidate) == libs.end()) {
			libs.push_back(std::move(candidate));
		}
	};
	
	size_t pos = 0;
	while(pos < content.size()) {
		const size_t lineEnd = content.find('\n', pos);
		std::string_view line = (lineEnd == std::string_view::npos)
		                        ? content.substr(pos)
		                        : content.substr(pos, lineEnd - pos);
		pos = (lineEnd == std::string_view::npos) ? content.size() : (lineEnd + 1);
		
		// Extract quoted tokens on this line: "key"  "value"
		std::vector<std::string_view> tokens;
		size_t q = 0;
		while(q < line.size()) {
			const size_t start = line.find('"', q);
			if(start == std::string_view::npos) {
				break;
			}
			size_t end = start + 1;
			while(end < line.size()) {
				if(line[end] == '\\' && end + 1 < line.size()) {
					end += 2;
					continue;
				}
				if(line[end] == '"') {
					break;
				}
				++end;
			}
			if(end >= line.size()) {
				break;
			}
			tokens.push_back(line.substr(start + 1, end - start - 1));
			q = end + 1;
		}
		
		if(tokens.size() < 2) {
			continue;
		}
		
		const std::string keyLower = toAsciiLowerLocator(tokens[0]);
		const std::string_view val = tokens[1];
		if(val.empty()) {
			continue;
		}
		
		const bool isPathKey = (keyLower == "path");
		const bool isNumericLegacyKey = !keyLower.empty()
		                                && std::all_of(keyLower.begin(), keyLower.end(), [](unsigned char c) {
			                                return std::isdigit(c) != 0;
		                                })
		                                && (val.find('/') != std::string_view::npos
		                                    || val.find('\\') != std::string_view::npos);
		
		if(isPathKey || isNumericLegacyKey) {
			addUnique(unescapeVdfPath(val));
		}
	}
	
	return libs;
}

/*!
 * Validates a directory listing against required Arx Fatalis data files
 * (case-insensitive check for .pak archives or unpacked game/graph/sfx directories).
 */
inline ArxDataValidation checkArxPakFiles(const std::vector<std::string> & fileNames,
                                          const std::vector<std::string> & dirNames = { }) {
	ArxDataValidation res;
	for(const std::string & f : fileNames) {
		const std::string lower = toAsciiLowerLocator(f);
		if(lower == "data.pak") {
			res.hasDataPak = true;
		} else if(lower == "sfx.pak") {
			res.hasSfxPak = true;
		} else if(lower == "loc.pak" || lower == "loc_default.pak") {
			res.hasLocPak = true;
		} else if(lower == "speech.pak" || lower == "speech_default.pak") {
			res.hasSpeechPak = true;
		}
	}
	
	bool hasGameDir = false;
	bool hasGraphDir = false;
	bool hasSfxDir = false;
	for(const std::string & d : dirNames) {
		const std::string lower = toAsciiLowerLocator(d);
		if(lower == "game") {
			hasGameDir = true;
		} else if(lower == "graph") {
			hasGraphDir = true;
		} else if(lower == "sfx") {
			hasSfxDir = true;
		}
	}
	res.hasUnpackedDirs = (hasGameDir && hasGraphDir && hasSfxDir);
	
	if(!res.hasDataPak && !res.hasUnpackedDirs) {
		res.missingFiles.emplace_back("data.pak");
	}
	if(!res.hasSfxPak && !res.hasUnpackedDirs) {
		res.missingFiles.emplace_back("sfx.pak");
	}
	if(!res.hasLocPak && !res.hasUnpackedDirs) {
		res.missingFiles.emplace_back("loc.pak");
	}
	if(!res.hasSpeechPak && !res.hasUnpackedDirs) {
		res.missingFiles.emplace_back("speech.pak");
	}
	
	// Full game has all 4 archives; demo or unpacked installs are also accepted cleanly
	res.valid = res.hasUnpackedDirs || (res.hasDataPak && res.hasSfxPak && res.hasLocPak);
	return res;
}

/*!
 * Appends a directory path to data.dirs text content if not already listed.
 */
inline std::string appendUniqueDataDirLine(std::string_view existingContent, std::string_view newDir) {
	std::string target(newDir);
	while(!target.empty() && (target.back() == '\r' || target.back() == '\n')) {
		target.pop_back();
	}
	if(target.empty()) {
		return std::string(existingContent);
	}
	
	std::string out;
	bool alreadyPresent = false;
	size_t pos = 0;
	while(pos < existingContent.size()) {
		const size_t end = existingContent.find('\n', pos);
		std::string_view line = (end == std::string_view::npos)
		                        ? existingContent.substr(pos)
		                        : existingContent.substr(pos, end - pos);
		pos = (end == std::string_view::npos) ? existingContent.size() : (end + 1);
		while(!line.empty() && line.back() == '\r') {
			line.remove_suffix(1);
		}
		if(line.empty()) {
			continue;
		}
		if(line == target) {
			alreadyPresent = true;
		}
		out.append(line);
		out.push_back('\n');
	}
	
	if(!alreadyPresent) {
		out.append(target);
		out.push_back('\n');
	}
	return out;
}

inline std::pair<path, ArxDataValidation> validateArxDataDir(const path & dir) {
	auto inspect = [](const path & candidate) -> ArxDataValidation {
		if(!is_directory(candidate)) {
			ArxDataValidation empty;
			empty.missingFiles = { "data.pak", "sfx.pak", "loc.pak", "speech.pak" };
			return empty;
		}
		std::vector<std::string> files;
		std::vector<std::string> dirs;
		for(directory_iterator it(candidate); !it.end(); ++it) {
			if(it.is_directory()) {
				dirs.push_back(it.name());
			} else {
				files.push_back(it.name());
			}
		}
		return checkArxPakFiles(files, dirs);
	};
	
	ArxDataValidation direct = inspect(dir);
	if(direct.valid) {
		return { dir, direct };
	}
	
	const path subData = dir / "data";
	if(is_directory(subData)) {
		ArxDataValidation nested = inspect(subData);
		if(nested.valid) {
			return { subData, nested };
		}
	}
	
	return { dir, direct };
}

} // namespace fs

#endif // ARX_IO_FS_GAMEDATALOCATOR_H
