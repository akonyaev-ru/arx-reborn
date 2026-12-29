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

#ifndef ARX_TESTS_GRAPHICS_PROCEDURALPBRTEST_H
#define ARX_TESTS_GRAPHICS_PROCEDURALPBRTEST_H

#include <cppunit/TestCase.h>
#include <cppunit/extensions/HelperMacros.h>

class ProceduralPbrTest final : public CppUnit::TestFixture {
	
	CPPUNIT_TEST_SUITE(ProceduralPbrTest);
	CPPUNIT_TEST(whitelistClassifierRejectsUiFacesClothTest);
	CPPUNIT_TEST(proceduralNormalAndOrmGenerationTest);
	CPPUNIT_TEST(adaptiveRenderScaleByResolutionTest);
	CPPUNIT_TEST_SUITE_END();
	
public:
	
	void whitelistClassifierRejectsUiFacesClothTest();
	void proceduralNormalAndOrmGenerationTest();
	void adaptiveRenderScaleByResolutionTest();
	
};

#endif // ARX_TESTS_GRAPHICS_PROCEDURALPBRTEST_H
