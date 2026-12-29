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

#include "gui/RemasterQoLTest.h"

#include "gui/hud/RemasterQoL.h"

CppUnit::AutoRegisterSuite<RemasterQoLTest> g_registerRemasterQoLTest;

void RemasterQoLTest::stealthExposureCurveAndThresholdTest() {
	using namespace remaster_qol;
	
	const float threshold = 22.f; // GetPlayerStealth() with 70 stealth
	
	// Standing in bright light, not sneaking -> HUD unobtrusive (hidden)
	const StealthExposureState brightIdle = computeStealthExposure(40.f, threshold, false, false, 0.f);
	CPPUNIT_ASSERT(!brightIdle.visible);
	CPPUNIT_ASSERT(!brightIdle.hidden);
	CPPUNIT_ASSERT(brightIdle.exposure > 0.5f);
	
	// Standing in shadow, even without sneaking -> visible and hidden (< 0.5)
	const StealthExposureState shadowIdle = computeStealthExposure(10.f, threshold, false, false, 0.f);
	CPPUNIT_ASSERT(shadowIdle.visible);
	CPPUNIT_ASSERT(shadowIdle.hidden);
	CPPUNIT_ASSERT(shadowIdle.exposure >= 0.f && shadowIdle.exposure < 0.49f);
	
	// Sneaking across threshold -> stays visible continuously, crosses 0.5 cleanly
	const StealthExposureState sneakBelow = computeStealthExposure(21.5f, threshold, true, false, 0.f);
	const StealthExposureState sneakAbove = computeStealthExposure(22.5f, threshold, true, false, 0.f);
	CPPUNIT_ASSERT(sneakBelow.visible && sneakBelow.hidden && sneakBelow.exposure < 0.5f);
	CPPUNIT_ASSERT(sneakAbove.visible && !sneakAbove.hidden && sneakAbove.exposure > 0.5f);
	
	// Lit torch overrides shadow cover completely
	const StealthExposureState torchSneak = computeStealthExposure(2.f, threshold, true, true, 0.f);
	CPPUNIT_ASSERT(torchSneak.visible);
	CPPUNIT_ASSERT(!torchSneak.hidden);
	CPPUNIT_ASSERT(torchSneak.torchExposed);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, double(torchSneak.exposure), 1e-4);
	
	// Invisibility forces hidden=true, exposure=0, visible=true
	const StealthExposureState invis = computeStealthExposure(60.f, threshold, false, true, 1.f);
	CPPUNIT_ASSERT(invis.visible);
	CPPUNIT_ASSERT(invis.hidden);
	CPPUNIT_ASSERT(invis.invisible);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(invis.exposure), 1e-4);
	
	// Colors distinguish shadow (cool blue > red) vs exposed (warm red > blue)
	const Color shadowCol = stealthExposureColor(shadowIdle);
	const Color litCol = stealthExposureColor(sneakAbove);
	CPPUNIT_ASSERT(shadowCol.b > shadowCol.r);
	CPPUNIT_ASSERT(litCol.r > litCol.b);
}

void RemasterQoLTest::keyClassNameAndDoorSpecMatchingTest() {
	using namespace remaster_qol;
	
	// Real Arx key classes
	CPPUNIT_ASSERT(isKeyItemClassName("key_base"));
	CPPUNIT_ASSERT(isKeyItemClassName("key_bank"));
	CPPUNIT_ASSERT(isKeyItemClassName("key_oliverquest"));
	CPPUNIT_ASSERT(isKeyItemClassName("mauld_key"));
	CPPUNIT_ASSERT(isKeyItemClassName("dissident_key"));
	CPPUNIT_ASSERT(isKeyItemClassName("KEY_CRYPT"));
	
	// Excluded classes (keyrings handled via g_playerKeyring, non-keys never matched)
	CPPUNIT_ASSERT(!isKeyItemClassName("keyring"));
	CPPUNIT_ASSERT(!isKeyItemClassName("keyring_3key"));
	CPPUNIT_ASSERT(!isKeyItemClassName("lockpicks"));
	CPPUNIT_ASSERT(!isKeyItemClassName("monkey"));
	CPPUNIT_ASSERT(!isKeyItemClassName("turkey"));
	CPPUNIT_ASSERT(!isKeyItemClassName(""));
	
	// Door £key spec matching (exact, multi-key ISIN, case-insensitive, prefix-safe)
	CPPUNIT_ASSERT(matchesDoorKeySpec("key_base_0015", "key_base_0015"));
	CPPUNIT_ASSERT(matchesDoorKeySpec("KEY_BASE_0015", "key_base_0015"));
	CPPUNIT_ASSERT(matchesDoorKeySpec("key_base_0012 key_base_0015", "key_base_0015"));
	CPPUNIT_ASSERT(!matchesDoorKeySpec("key_base_00150", "key_base_0015"));
	CPPUNIT_ASSERT(!matchesDoorKeySpec("NOKEY", "key_base_0015"));
	CPPUNIT_ASSERT(!matchesDoorKeySpec("none", "key_base_0015"));
	CPPUNIT_ASSERT(!matchesDoorKeySpec("", "key_base_0015"));
}

void RemasterQoLTest::precastHotkeyBadgeFormattingTest() {
	using namespace remaster_qol;
	
	CPPUNIT_ASSERT_EQUAL(std::string("1"), formatPrecastHotkeyBadge("1", 0));
	CPPUNIT_ASSERT_EQUAL(std::string("2"), formatPrecastHotkeyBadge("kp_2", 1));
	CPPUNIT_ASSERT_EQUAL(std::string("3"), formatPrecastHotkeyBadge("Numpad 3", 2));
	CPPUNIT_ASSERT_EQUAL(std::string("F1"), formatPrecastHotkeyBadge("f1", 0));
	CPPUNIT_ASSERT_EQUAL(std::string("2"), formatPrecastHotkeyBadge("---", 1));
	CPPUNIT_ASSERT_EQUAL(std::string("3"), formatPrecastHotkeyBadge("Space", 2));
}

void RemasterQoLTest::equipmentComparisonFormattingTest() {
	using namespace remaster_qol;
	
	// Better sword vs equipped sword
	CPPUNIT_ASSERT_EQUAL(std::string(" [Урон: 14 (+4)]"),
	                     formatEquipmentComparisonSuffix(14.f, 10.f, 0.f, 0.f, 0.f, 0.f, true, true));
	// Worse armor + better magic resist in English
	CPPUNIT_ASSERT_EQUAL(std::string(" [AC: 5 (-2) | MRes: 10 (+10)]"),
	                     formatEquipmentComparisonSuffix(0.f, 0.f, 5.f, 7.f, 10.f, 0.f, true, false));
	// Empty slot (no peer) shows raw stats without delta
	CPPUNIT_ASSERT_EQUAL(std::string(" [Урон: 8]"),
	                     formatEquipmentComparisonSuffix(8.f, 0.f, 0.f, 0.f, 0.f, 0.f, false, true));
	// Zero stats -> empty suffix
	CPPUNIT_ASSERT_EQUAL(std::string(),
	                     formatEquipmentComparisonSuffix(0.f, 0.f, 0.f, 0.f, 0.f, 0.f, false, true));
}

void RemasterQoLTest::structuredQuestBookFormattingTest() {
	using namespace remaster_qol;
	
	const std::vector<std::string> raw = {
		"  Найти ключ от камеры  ",
		"",
		"Найти ключ от камеры",
		"Поговорить с Культаром"
	};
	const std::string formatted = formatStructuredQuestBook(raw, true);
	// Newest entry (#2) appears first, duplicate removed
	const size_t posLatest = formatted.find("Запись #2 (последняя)");
	const size_t posOlder = formatted.find("Запись #1");
	CPPUNIT_ASSERT(posLatest != std::string::npos);
	CPPUNIT_ASSERT(posOlder != std::string::npos);
	CPPUNIT_ASSERT(posLatest < posOlder);
	CPPUNIT_ASSERT(formatted.find("Поговорить с Культаром") < formatted.find("Найти ключ от камеры"));
}

void RemasterQoLTest::worldLootHighlightFilterTest() {
	using namespace remaster_qol;
	
	const float maxSq = 520.f * 520.f;
	CPPUNIT_ASSERT(isWorldLootHighlightable(true, true, true, false, 100.f * 100.f, maxSq));
	// Never highlight switches/fixtures (isItem=false), movable stools, non-interactive, or far items
	CPPUNIT_ASSERT(!isWorldLootHighlightable(false, true, true, false, 50.f * 50.f, maxSq));
	CPPUNIT_ASSERT(!isWorldLootHighlightable(true, true, true, true, 50.f * 50.f, maxSq));
	CPPUNIT_ASSERT(!isWorldLootHighlightable(true, false, true, false, 50.f * 50.f, maxSq));
	CPPUNIT_ASSERT(!isWorldLootHighlightable(true, true, false, false, 50.f * 50.f, maxSq));
	CPPUNIT_ASSERT(!isWorldLootHighlightable(true, true, true, false, 600.f * 600.f, maxSq));
}
