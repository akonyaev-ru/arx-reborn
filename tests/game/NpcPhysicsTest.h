/*
 * Copyright 2026 Arx Reborn Contributors
 *
 * This file is part of Arx Reborn, a fork of Arx Libertatis.
 *
 * Arx Reborn is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef ARX_TESTS_GAME_NPCPHYSICSTEST_H
#define ARX_TESTS_GAME_NPCPHYSICSTEST_H

#include <cppunit/TestCase.h>
#include <cppunit/extensions/HelperMacros.h>

class NpcPhysicsTest final : public CppUnit::TestFixture {
	
	CPPUNIT_TEST_SUITE(NpcPhysicsTest);
	CPPUNIT_TEST(springFrameRateInvarianceTest);
	CPPUNIT_TEST(exponentialKnockbackInvarianceTest);
	CPPUNIT_TEST(cylinderBounceReflectionTest);
	CPPUNIT_TEST(gazeYawPitchConventionTest);
	CPPUNIT_TEST(boneExtraRotationQuaternionTest);
	CPPUNIT_TEST(ballisticJumpApexAndFpsInvarianceTest);
	CPPUNIT_TEST(airControlAndSpeedCapTest);
	CPPUNIT_TEST(wallSlidePreservesMomentumTest);
	CPPUNIT_TEST(landingCameraSpringCriticalDampingTest);
	CPPUNIT_TEST(propImpactStaggerAndFootKickTest);
	CPPUNIT_TEST(closestPointOnTriangleGeometryTest);
	CPPUNIT_TEST(combatCameraAngularSpringDampingTest);
	CPPUNIT_TEST(combatKickConeAndKnockbackTest);
	CPPUNIT_TEST(timedParryWindowAndRiposteTest);
	CPPUNIT_TEST_SUITE_END();
	
public:
	
	void springFrameRateInvarianceTest();
	void exponentialKnockbackInvarianceTest();
	void cylinderBounceReflectionTest();
	void gazeYawPitchConventionTest();
	void boneExtraRotationQuaternionTest();
	void ballisticJumpApexAndFpsInvarianceTest();
	void airControlAndSpeedCapTest();
	void wallSlidePreservesMomentumTest();
	void landingCameraSpringCriticalDampingTest();
	void propImpactStaggerAndFootKickTest();
	void closestPointOnTriangleGeometryTest();
	void combatCameraAngularSpringDampingTest();
	void combatKickConeAndKnockbackTest();
	void timedParryWindowAndRiposteTest();
	
};

#endif // ARX_TESTS_GAME_NPCPHYSICSTEST_H
