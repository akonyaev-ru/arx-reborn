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

#include "io/fs/GameDataLocatorTest.h"

#include "io/fs/GameDataLocator.h"

CppUnit::AutoRegisterSuite<GameDataLocatorTest> g_registerGameDataLocatorTest;

void GameDataLocatorTest::parseSteamLibraryFoldersVdfTest() {
	const std::string vdf = R"(
"libraryfolders"
{
	"0"
	{
		"path"		"C:\\Program Files (x86)\\Steam"
		"label"		""
	}
	"1"
	{
		"path"		"D:\\SteamLibrary\\"
		"totalsize"	"500000000000"
	}
	"2"		"/Volumes/GamesSSD/SteamLibrary"
}
)";
	
	const std::vector<std::string> libs = fs::parseSteamLibraryFoldersVdf(vdf);
	CPPUNIT_ASSERT_EQUAL(size_t(3), libs.size());
	CPPUNIT_ASSERT_EQUAL(std::string("C:/Program Files (x86)/Steam"), libs[0]);
	CPPUNIT_ASSERT_EQUAL(std::string("D:/SteamLibrary"), libs[1]);
	CPPUNIT_ASSERT_EQUAL(std::string("/Volumes/GamesSSD/SteamLibrary"), libs[2]);
}

void GameDataLocatorTest::checkArxPakFilesValidationTest() {
	// Full Steam/GOG install (mixed case)
	const fs::ArxDataValidation full = fs::checkArxPakFiles({ "DATA.PAK", "Sfx.pak", "loc.pak", "SPEECH.PAK" });
	CPPUNIT_ASSERT(full.valid);
	CPPUNIT_ASSERT(full.missingFiles.empty());
	
	// Partial/empty folder reports exact missing files
	const fs::ArxDataValidation partial = fs::checkArxPakFiles({ "data.pak", "readme.txt" });
	CPPUNIT_ASSERT(!partial.valid);
	CPPUNIT_ASSERT_EQUAL(size_t(3), partial.missingFiles.size());
	CPPUNIT_ASSERT_EQUAL(std::string("sfx.pak"), partial.missingFiles[0]);
	
	// Unpacked install (game + graph + sfx directories)
	const fs::ArxDataValidation unpacked = fs::checkArxPakFiles({ }, { "game", "graph", "sfx" });
	CPPUNIT_ASSERT(unpacked.valid);
	CPPUNIT_ASSERT(unpacked.hasUnpackedDirs);
}

void GameDataLocatorTest::appendUniqueDataDirLineTest() {
	const std::string initial = "/Users/player/Steam/Arx Fatalis\n";
	const std::string dup = fs::appendUniqueDataDirLine(initial, "/Users/player/Steam/Arx Fatalis");
	CPPUNIT_ASSERT_EQUAL(initial, dup);
	
	const std::string added = fs::appendUniqueDataDirLine(initial, "/Volumes/Games/Arx Fatalis");
	CPPUNIT_ASSERT_EQUAL(std::string("/Users/player/Steam/Arx Fatalis\n/Volumes/Games/Arx Fatalis\n"), added);
}
