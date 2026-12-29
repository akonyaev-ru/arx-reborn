/*
 * Copyright 2026 Arx Reborn Contributors
 *
 * This file is part of Arx Reborn (based on Arx Libertatis).
 *
 * Arx Reborn is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef ARX_TESTS_INPUT_GAMEPADMATHTEST_H
#define ARX_TESTS_INPUT_GAMEPADMATHTEST_H

#include <cppunit/TestCase.h>
#include <cppunit/extensions/HelperMacros.h>

class GamepadMathTest final : public CppUnit::TestFixture {
	
	CPPUNIT_TEST_SUITE(GamepadMathTest);
	CPPUNIT_TEST(radialDeadzoneResponseTest);
	CPPUNIT_TEST(radialWheelSliceAndSlotTest);
	CPPUNIT_TEST(magicWheelPaginationAndCameraInvarianceTest);
	CPPUNIT_TEST_SUITE_END();
	
public:
	
	void radialDeadzoneResponseTest();
	void radialWheelSliceAndSlotTest();
	void magicWheelPaginationAndCameraInvarianceTest();
	
};

#endif // ARX_TESTS_INPUT_GAMEPADMATHTEST_H
