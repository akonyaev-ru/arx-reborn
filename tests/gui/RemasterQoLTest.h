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

#ifndef ARX_TESTS_GUI_REMASTERQOLTEST_H
#define ARX_TESTS_GUI_REMASTERQOLTEST_H

#include <cppunit/TestCase.h>
#include <cppunit/extensions/HelperMacros.h>

class RemasterQoLTest final : public CppUnit::TestFixture {
	
	CPPUNIT_TEST_SUITE(RemasterQoLTest);
	CPPUNIT_TEST(stealthExposureCurveAndThresholdTest);
	CPPUNIT_TEST(keyClassNameAndDoorSpecMatchingTest);
	CPPUNIT_TEST(precastHotkeyBadgeFormattingTest);
	CPPUNIT_TEST(equipmentComparisonFormattingTest);
	CPPUNIT_TEST(structuredQuestBookFormattingTest);
	CPPUNIT_TEST(worldLootHighlightFilterTest);
	CPPUNIT_TEST_SUITE_END();
	
public:
	
	void stealthExposureCurveAndThresholdTest();
	void keyClassNameAndDoorSpecMatchingTest();
	void precastHotkeyBadgeFormattingTest();
	void equipmentComparisonFormattingTest();
	void structuredQuestBookFormattingTest();
	void worldLootHighlightFilterTest();
	
};

#endif // ARX_TESTS_GUI_REMASTERQOLTEST_H
