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

#include "input/GamepadMathTest.h"

#include <cmath>

#include "input/GamepadMath.h"

CppUnit::AutoRegisterSuite<GamepadMathTest> g_registerGamepadMathTest;

void GamepadMathTest::radialDeadzoneResponseTest() {
	
	// Inside inner deadzone -> strictly zero (eliminates analog drift)
	const Vec2f zero1 = gamepad_math::applyRadialDeadzone(Vec2f(0.10f, -0.10f));
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(zero1.x), 1e-6);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(zero1.y), 1e-6);
	
	// Mid-tilt -> smooth non-linear response preserving direction
	const Vec2f mid = gamepad_math::applyRadialDeadzone(Vec2f(0.55f, 0.f));
	CPPUNIT_ASSERT(mid.x > 0.20f && mid.x < 0.55f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(mid.y), 1e-6);
	
	// Full deflection at/past outer deadzone -> saturates cleanly at unit circle
	const Vec2f full = gamepad_math::applyRadialDeadzone(Vec2f(0.98f, 0.f));
	CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, double(full.x), 1e-5);
	
	// Diagonal unit direction stays bounded <= 1.0
	const Vec2f diag = gamepad_math::applyRadialDeadzone(Vec2f(1.f, 1.f));
	const float diagLen = std::sqrt(diag.x * diag.x + diag.y * diag.y);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, double(diagLen), 1e-5);
}

void GamepadMathTest::cameraDeltaFrameRateInvarianceTest() {
	
	// Frame-rate invariance: 60 FPS x 60 frames == 120 FPS x 120 frames
	const Vec2f stick(0.75f, -0.50f);
	Vec2f sum60(0.f);
	for(int i = 0; i < 60; i++) {
		sum60 += gamepad_math::computeGamepadCameraDelta(stick, 1.f / 60.f);
	}
	Vec2f sum120(0.f);
	for(int i = 0; i < 120; i++) {
		sum120 += gamepad_math::computeGamepadCameraDelta(stick, 1.f / 120.f);
	}
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(sum60.x), double(sum120.x), 1e-2);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(sum60.y), double(sum120.y), 1e-2);
}
