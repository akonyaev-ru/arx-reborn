/*
 * Copyright 2026 Arx Reborn Contributors
 *
 * This file is part of Arx Reborn (fork of Arx Libertatis).
 *
 * Arx Reborn is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef ARX_TESTS_GRAPHICS_GLBMESHTEST_H
#define ARX_TESTS_GRAPHICS_GLBMESHTEST_H

#include <cppunit/TestCase.h>
#include <cppunit/extensions/HelperMacros.h>

class GlbMeshTest final : public CppUnit::TestFixture {
	
	CPPUNIT_TEST_SUITE(GlbMeshTest);
	CPPUNIT_TEST(parseValidTriangleAndCoordinateRotationTest);
	CPPUNIT_TEST(materialMappingAndFlagInheritanceTest);
	CPPUNIT_TEST(rejectCorruptOrTruncatedGlbTest);
	CPPUNIT_TEST_SUITE_END();
	
public:
	
	void parseValidTriangleAndCoordinateRotationTest();
	void materialMappingAndFlagInheritanceTest();
	void rejectCorruptOrTruncatedGlbTest();
	
};

#endif // ARX_TESTS_GRAPHICS_GLBMESHTEST_H
