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

void GamepadMathTest::radialWheelSliceAndSlotTest() {
	
	// Center cancel zone returns -1
	CPPUNIT_ASSERT_EQUAL(-1, gamepad_math::computeRadialWheelSlice(Vec2f(0.1f, -0.1f), 8, 0.25f));
	
	// 8 slices clockwise from 12 o'clock (-Y): Top=0, Right=2, Bottom=4, Left=6
	CPPUNIT_ASSERT_EQUAL(0, gamepad_math::computeRadialWheelSlice(Vec2f(0.f, -1.f), 8, 0.25f));
	CPPUNIT_ASSERT_EQUAL(1, gamepad_math::computeRadialWheelSlice(Vec2f(0.7f, -0.7f), 8, 0.25f));
	CPPUNIT_ASSERT_EQUAL(2, gamepad_math::computeRadialWheelSlice(Vec2f(1.f, 0.f), 8, 0.25f));
	CPPUNIT_ASSERT_EQUAL(4, gamepad_math::computeRadialWheelSlice(Vec2f(0.f, 1.f), 8, 0.25f));
	CPPUNIT_ASSERT_EQUAL(6, gamepad_math::computeRadialWheelSlice(Vec2f(-1.f, 0.f), 8, 0.25f));
	
	// Slot 0 sits at 12 o'clock above center, slot 2 at 3 o'clock right of center
	const Vec2f c(500.f, 400.f);
	const Vec2f s0 = gamepad_math::computeRadialSlotPosition(c, 150.f, 0, 8);
	const Vec2f s2 = gamepad_math::computeRadialSlotPosition(c, 150.f, 2, 8);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(500.0, double(s0.x), 1e-3);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(250.0, double(s0.y), 1e-3);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(650.0, double(s2.x), 1e-3);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(400.0, double(s2.y), 1e-3);
}

void GamepadMathTest::magicWheelPaginationAndCameraInvarianceTest() {
	
	// Pagination for 17 spells across 8-slot pages -> 3 pages (8, 8, 1) with wrap-around
	const auto p0 = gamepad_math::selectMagicWheelPageSlice(17, 0, 8);
	CPPUNIT_ASSERT_EQUAL(size_t(3), p0.totalPages);
	CPPUNIT_ASSERT_EQUAL(size_t(0), p0.pageStart);
	CPPUNIT_ASSERT_EQUAL(size_t(8), p0.pageCount);
	
	const auto p2 = gamepad_math::selectMagicWheelPageSlice(17, 2, 8);
	CPPUNIT_ASSERT_EQUAL(size_t(16), p2.pageStart);
	CPPUNIT_ASSERT_EQUAL(size_t(1), p2.pageCount);
	
	const auto pWrap = gamepad_math::selectMagicWheelPageSlice(17, 3, 8);
	CPPUNIT_ASSERT_EQUAL(size_t(0), pWrap.clampedPage);
	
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
