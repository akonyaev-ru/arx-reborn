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

#include "game/NpcPhysicsTest.h"

#include <cmath>

#include "game/npc/NpcPhysicsMath.h"
#include "graphics/Math.h"

CppUnit::AutoRegisterSuite<NpcPhysicsTest> g_registerNpcPhysicsTest;

void NpcPhysicsTest::springFrameRateInvarianceTest() {
	
	// Simulate 200 ms after a frontal hit impulse at 30 FPS vs 240 FPS (critically damped, zero oscillation)
	Vec3f angle30(0.f), vel30(-110.f, 35.f, 40.f);
	Vec3f angle240(0.f), vel240(-110.f, 35.f, 40.f);
	
	for(int i = 0; i < 6; i++) {
		npc_physics::stepNpcAngularSpring(angle30, vel30, 340.f, 38.5f, 1.f / 30.f);
	}
	for(int i = 0; i < 48; i++) {
		npc_physics::stepNpcAngularSpring(angle240, vel240, 340.f, 38.5f, 1.f / 240.f);
	}
	
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(angle240.x), double(angle30.x), 0.35);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(angle240.y), double(angle30.y), 0.25);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(angle240.z), double(angle30.z), 0.25);
	// Critically damped negative impulse must NOT overshoot into positive wobble
	CPPUNIT_ASSERT(angle240.x <= 0.05f);
	
	// After 1.0s total, the damped spring must return cleanly to rest (0, 0, 0)
	for(int i = 0; i < 200; i++) {
		npc_physics::stepNpcAngularSpring(angle240, vel240, 340.f, 38.5f, 1.f / 240.f);
	}
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(angle240.x), 1e-4);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(vel240.x), 1e-4);
}

void NpcPhysicsTest::exponentialKnockbackInvarianceTest() {
	
	Vec3f fm30(40.f, 0.f, -25.f);
	Vec3f fm240 = fm30;
	Vec3f total30(0.f), total240(0.f);
	
	for(int i = 0; i < 6; i++) {
		total30 += npc_physics::stepNpcExponentialForcedMove(fm30, 12.5f, 1.f / 30.f);
	}
	for(int i = 0; i < 48; i++) {
		total240 += npc_physics::stepNpcExponentialForcedMove(fm240, 12.5f, 1.f / 240.f);
	}
	
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(total240.x), double(total30.x), 0.15);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(total240.z), double(total30.z), 0.15);
}

void NpcPhysicsTest::cylinderBounceReflectionTest() {
	
	// Object glances off the +X side of an NPC standing at (0, 0, 0) while travelling predominantly along +Z into -X
	const Vec3f npcPos(0.f, 0.f, 0.f);
	const Vec3f hitPos(25.f, -80.f, 0.f);
	const Vec3f incoming(-60.f, 10.f, 80.f);
	
	const Vec3f reflected = npc_physics::reflectThrownVelocityOnCylinder(incoming, npcPos, -165.f, hitPos);
	
	// Must bounce outward (+X) while preserving forward glancing +Z component (unlike vanilla blind -0.3 * Z reversal!)
	CPPUNIT_ASSERT(reflected.x > 0.f);
	CPPUNIT_ASSERT(reflected.z > 0.f);
}

void NpcPhysicsTest::gazeYawPitchConventionTest() {
	
	// NPC at origin facing +Z (yaw = 0°); in Arx +Y points down
	const Vec3f npcEye(0.f, -150.f, 0.f);
	
	// Crouching player in front (+Z) and lower (+Y > npcEye.y) -> positive downward pitch, ~0 yaw
	auto [yawDown, pitchDown] = npc_physics::computeNpcGazeYawPitch(npcEye, 0.f, Vec3f(0.f, -90.f, 120.f), 38.f, 22.f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(yawDown), 0.05);
	CPPUNIT_ASSERT(pitchDown > 15.f && pitchDown <= 22.f);
	
	// Player on stairs above (-Y < npcEye.y) -> negative upward pitch
	auto [yawUp, pitchUp] = npc_physics::computeNpcGazeYawPitch(npcEye, 0.f, Vec3f(0.f, -210.f, 120.f), 38.f, 22.f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(yawUp), 0.05);
	CPPUNIT_ASSERT(pitchUp < -15.f && pitchUp >= -22.f);
	
	// Player behind NPC (> 110° cone) -> returns (0, 0) so NPC neck never twists backward
	auto [yawBehind, pitchBehind] = npc_physics::computeNpcGazeYawPitch(npcEye, 0.f, Vec3f(0.f, -150.f, -150.f), 38.f, 22.f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(yawBehind), 1e-4);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(pitchBehind), 1e-4);
}

void NpcPhysicsTest::boneExtraRotationQuaternionTest() {
	
	// Zero offset must produce exact identity quaternion (no bone drift at rest)
	const glm::quat qZero = angleToQuatForExtraRotation(Anglef(0.f, 0.f, 0.f));
	CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, double(qZero.w), 1e-5);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(qZero.x), 1e-5);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(qZero.y), 1e-5);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(qZero.z), 1e-5);
	
	// Composed gaze + spring impulse must remain unit-length quaternion with finite components
	const glm::quat qHit = angleToQuatForExtraRotation(Anglef(-14.f, 18.f, -9.f));
	const float norm = glm::length(qHit);
	CPPUNIT_ASSERT(std::isfinite(norm));
	CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, double(norm), 1e-4);
}

void NpcPhysicsTest::ballisticJumpApexAndFpsInvarianceTest() {
	
	auto simulateJump = [](float dtMs, float holdDurationMs) -> std::pair<float, float> {
		float y = 0.f;
		float vy = npc_physics::jumpInitialVelocityY();
		float elapsed = 0.f;
		float minY = 0.f;
		while(elapsed < 1000.f) {
			float dy = 0.f;
			const bool holding = elapsed < holdDurationMs;
			npc_physics::stepBallisticJumpY(dy, vy, holding, elapsed, dtMs);
			y += dy;
			minY = std::min(minY, y);
			if(vy > 0.f && y >= 0.f) {
				break;
			}
		}
		return { -minY, elapsed };
	};
	
	auto [apex30, time30] = simulateJump(1000.f / 30.f, 1000.f);
	auto [apex60, time60] = simulateJump(1000.f / 60.f, 1000.f);
	auto [apex120, time120] = simulateJump(1000.f / 120.f, 1000.f);
	auto [apex240, time240] = simulateJump(1000.f / 240.f, 1000.f);
	
	// Full jump apex must preserve level-design safety band (~135 units) across all display refresh rates
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(npc_physics::kJumpApexHeight), double(apex240), 0.35);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(apex240), double(apex30), 0.45);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(apex240), double(apex60), 0.35);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(apex240), double(apex120), 0.25);
	CPPUNIT_ASSERT(time60 > 480.f && time60 < 560.f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(double(time240), double(time120), 12.0);
	
	// Variable jump height: releasing jump early (60 ms tap) must produce a noticeably lower short hop
	auto [shortApex, shortTime] = simulateJump(1000.f / 120.f, 60.f);
	CPPUNIT_ASSERT(shortApex >= 75.f && shortApex <= 108.f);
	CPPUNIT_ASSERT(shortTime < time120 - 65.f);
}

void NpcPhysicsTest::airControlAndSpeedCapTest() {
	
	// 1. Standing jump followed by mid-air strafe/backward input must build responsive air movement
	Vec3f velStandStrafe(0.f);
	const float strafeCap = npc_physics::computeMaxAirSpeed(false, false, false);
	for(int i = 0; i < 18; i++) {
		npc_physics::stepAirHorizontalVelocity(velStandStrafe, Vec3f(1.f, 0.f, 0.f), strafeCap, 16.f);
	}
	CPPUNIT_ASSERT(velStandStrafe.x > 0.50f && velStandStrafe.x <= strafeCap + 1e-4f);
	
	// 2. Releasing movement keys mid-air must glide smoothly instead of stopping like a brick
	Vec3f velGlide(0.74f, 0.f, 0.f);
	for(int i = 0; i < 15; i++) {
		npc_physics::stepAirHorizontalVelocity(velGlide, Vec3f(0.f), 0.76f, 16.f);
	}
	CPPUNIT_ASSERT(velGlide.x > 0.50f);
	
	// 3. Diagonal air steering must never escalate speed past maxAirSpeed (no bunny-hop exploit)
	Vec3f velSteer(0.76f, 0.f, 0.f);
	for(int i = 0; i < 30; i++) {
		const float ang = float(i) * 0.08f;
		npc_physics::stepAirHorizontalVelocity(velSteer, Vec3f(std::cos(ang), 0.f, std::sin(ang)), 0.76f, 8.f);
		const float spd = std::sqrt(velSteer.x * velSteer.x + velSteer.z * velSteer.z);
		CPPUNIT_ASSERT(spd <= 0.7605f);
	}
}

void NpcPhysicsTest::wallSlidePreservesMomentumTest() {
	
	// Player jumps diagonally at (0.5, 0, 0.5) against an X-blocking wall and slides along +Z over 16 ms
	const Vec3f prevVel(0.50f, 0.f, 0.50f);
	const Vec3f actualSlideDelta(0.f, 0.f, 0.50f * 16.f);
	const Vec3f slid = npc_physics::projectHorizontalWallSlideVelocity(prevVel, actualSlideDelta, 16.f);
	
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(slid.x), 1e-4);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.50, double(slid.z), 1e-3);
}

void NpcPhysicsTest::landingCameraSpringCriticalDampingTest() {
	
	// Ledge step-up absorption (+36 units) must decay monotonically back to 0 without negative overshoot
	float stepOff = 36.f;
	float stepVel = 0.f;
	for(int i = 0; i < 90; i++) {
		npc_physics::stepLandingCameraSpring(stepOff, stepVel, 1.f / 120.f);
		CPPUNIT_ASSERT(stepOff >= -0.05f);
	}
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(stepOff), 1e-2);
	
	// Normal jump landing downward velocity impulse (vy ~ 1.09 -> v0 ~ 490) must dip ~9.5 units and settle cleanly to 0
	float landOff = 0.f;
	float landVel = 490.f;
	float peakDip = 0.f;
	for(int i = 0; i < 90; i++) {
		npc_physics::stepLandingCameraSpring(landOff, landVel, 1.f / 120.f);
		peakDip = std::max(peakDip, landOff);
		CPPUNIT_ASSERT(landOff >= -0.05f);
	}
	CPPUNIT_ASSERT(peakDip >= 7.5f && peakDip <= 12.5f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(landOff), 1e-2);
}

void NpcPhysicsTest::propImpactStaggerAndFootKickTest() {
	
	// Thrown wooden stool (surface ~7500, wood=1) at throw speed 205 must trigger full-body stagger & 20+ unit step-back
	const float stoolMass = npc_physics::estimatePropMassFactor(7500.f, 4.0f, 1);
	const float stoolThrowImpulse = npc_physics::computePropEffectiveImpulse(Vec3f(0.f, -20.f, 205.f), stoolMass);
	CPPUNIT_ASSERT(stoolMass > 1.8f);
	CPPUNIT_ASSERT(npc_physics::shouldTriggerFullBodyPropStagger(stoolThrowImpulse));
	const float stoolKnock = npc_physics::computePropKnockbackDistance(stoolThrowImpulse, true);
	CPPUNIT_ASSERT(stoolKnock >= 20.f && stoolKnock <= 28.f);
	
	// Overhead-dropped stool falling onto NPC head (+vy = 110) must also trigger full-body stagger
	const float stoolDropImpulse = npc_physics::computePropEffectiveImpulse(Vec3f(0.f, 110.f, 0.f), stoolMass);
	CPPUNIT_ASSERT(npc_physics::shouldTriggerFullBodyPropStagger(stoolDropImpulse));
	
	// Gentle rolling mug ankle tap (surface ~800, speed 25) stays in procedural flinch tier
	const float mugMass = npc_physics::estimatePropMassFactor(800.f, 0.5f, 0);
	const float mugTapImpulse = npc_physics::computePropEffectiveImpulse(Vec3f(25.f, 0.f, 0.f), mugMass);
	CPPUNIT_ASSERT(!npc_physics::shouldTriggerFullBodyPropStagger(mugTapImpulse));
	
	// Foot-kicking a light mug vs a heavy stool while running (0.32 units/ms along +Z)
	const Vec3f kickMug = npc_physics::computeFootKickPropVelocity(Vec3f(0.f, 0.f, 0.32f), Vec3f(8.f, 0.f, 24.f), mugMass);
	const Vec3f kickStool = npc_physics::computeFootKickPropVelocity(Vec3f(0.f, 0.f, 0.32f), Vec3f(8.f, 0.f, 24.f), stoolMass);
	CPPUNIT_ASSERT(kickMug.z > kickStool.z);
	CPPUNIT_ASSERT(kickStool.z > 40.f);
	CPPUNIT_ASSERT(kickStool.y < -10.f); // Upward lift (-Y) prevents immediate floor snag
}

void NpcPhysicsTest::closestPointOnTriangleGeometryTest() {
	
	const Vec3f a(0.f, 0.f, 0.f);
	const Vec3f b(100.f, 0.f, 0.f);
	const Vec3f c(0.f, 100.f, 0.f);
	
	// Interior projection (unlike 2002 vid[0]-only check which missed by 50+ units)
	const Vec3f pInterior(30.f, 25.f, 18.f);
	const Vec3f cpInt = npc_physics::closestPointOnTriangle(pInterior, a, b, c);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, double(cpInt.x), 1e-4);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(25.0, double(cpInt.y), 1e-4);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(cpInt.z), 1e-4);
	
	// Hypotenuse edge projection
	const Vec3f pEdge(80.f, 80.f, -10.f);
	const Vec3f cpEdge = npc_physics::closestPointOnTriangle(pEdge, a, b, c);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(50.0, double(cpEdge.x), 1e-3);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(50.0, double(cpEdge.y), 1e-3);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(cpEdge.z), 1e-4);
	
	// Vertex C projection
	const Vec3f pVert(-15.f, 140.f, 5.f);
	const Vec3f cpVert = npc_physics::closestPointOnTriangle(pVert, a, b, c);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(cpVert.x), 1e-4);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(100.0, double(cpVert.y), 1e-4);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(cpVert.z), 1e-4);
}

void NpcPhysicsTest::combatCameraAngularSpringDampingTest() {
	
	// Overhead 2H strike impulse must stay bounded <= 3.2 deg and return monotonically to 0 without oscillation
	Vec3f ang(0.f);
	Vec3f vel = npc_physics::computeSwingCameraImpulse(2, 1.48f, 1.0f);
	CPPUNIT_ASSERT(vel.x > 30.f);
	
	float peakPitch = 0.f;
	for(int i = 0; i < 90; i++) {
		npc_physics::stepCombatCameraAngularSpring(ang, vel, 1.f / 120.f);
		peakPitch = std::max(peakPitch, ang.x);
		CPPUNIT_ASSERT(ang.x >= -0.02f && ang.x <= 3.201f);
	}
	CPPUNIT_ASSERT(peakPitch >= 0.5f && peakPitch <= 3.201f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, double(ang.x), 1e-3);
	
	// Regression test: looking slightly up in Arx [0, 360) MAKEANGLE (e.g. 355 deg = -5 deg)
	// must NEVER clamp to +89 deg (looking straight down at feet)!
	const float upPitch = npc_physics::applyClampedArxCameraPitchDeg(355.f, -2.f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(353.0, double(upPitch), 1e-3);
	const float maxUpPitch = npc_physics::applyClampedArxCameraPitchDeg(301.f, -10.f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(298.0, double(maxUpPitch), 1e-3);
	const float downPitch = npc_physics::applyClampedArxCameraPitchDeg(20.f, 2.5f);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(22.5, double(downPitch), 1e-3);
}

void NpcPhysicsTest::combatKickConeAndKnockbackTest() {
	
	const Vec3f pPos(0.f, 0.f, 0.f);
	const Vec3f pFwd(0.f, 0.f, 1.f);
	
	// Directly ahead within range -> hits
	CPPUNIT_ASSERT(npc_physics::isTargetInCombatKickCone(pPos, pFwd, Vec3f(10.f, -5.f, 120.f)));
	// Slightly angled (~30 deg) within range -> hits
	CPPUNIT_ASSERT(npc_physics::isTargetInCombatKickCone(pPos, pFwd, Vec3f(55.f, 0.f, 100.f)));
	// Behind player -> misses
	CPPUNIT_ASSERT(!npc_physics::isTargetInCombatKickCone(pPos, pFwd, Vec3f(0.f, 0.f, -60.f)));
	// Too far -> misses
	CPPUNIT_ASSERT(!npc_physics::isTargetInCombatKickCone(pPos, pFwd, Vec3f(0.f, 0.f, 240.f)));
	// Too high/low -> misses
	CPPUNIT_ASSERT(!npc_physics::isTargetInCombatKickCone(pPos, pFwd, Vec3f(0.f, -180.f, 90.f)));
	
	// Knockback & boss resistance
	const float normalKick = npc_physics::computeCombatKickKnockback(false, 1.0f);
	const float bossKick = npc_physics::computeCombatKickKnockback(true, 1.5f);
	CPPUNIT_ASSERT(normalKick >= 40.f && normalKick <= 58.f);
	CPPUNIT_ASSERT(bossKick <= 16.f);
	
	// Booting a wooden stool launches strongly forward with upward lift (-Y)
	const Vec3f stoolVel = npc_physics::computeCombatKickPropVelocity(Vec3f(0.f, 0.f, 1.f), 1.8f);
	CPPUNIT_ASSERT(stoolVel.z >= 240.f && stoolVel.z <= 460.f);
	CPPUNIT_ASSERT(stoolVel.y <= -65.f);
}

void NpcPhysicsTest::timedParryWindowAndRiposteTest() {
	
	const float bareWindow = npc_physics::computeTimedParryWindowMs(false);
	const float shieldWindow = npc_physics::computeTimedParryWindowMs(true);
	CPPUNIT_ASSERT(bareWindow >= 240.f && bareWindow <= 280.f);
	CPPUNIT_ASSERT(shieldWindow > bareWindow && shieldWindow <= 360.f);
	
	const Vec3f pPos(0.f, 0.f, 0.f);
	const Vec3f pFwd(0.f, 0.f, 1.f);
	// Front & angled front attacks can be parried
	CPPUNIT_ASSERT(npc_physics::isParryFacingAttacker(pPos, pFwd, Vec3f(0.f, 0.f, 90.f)));
	CPPUNIT_ASSERT(npc_physics::isParryFacingAttacker(pPos, pFwd, Vec3f(80.f, 0.f, 40.f)));
	// Backstab from behind cannot be parried
	CPPUNIT_ASSERT(!npc_physics::isParryFacingAttacker(pPos, pFwd, Vec3f(0.f, 0.f, -90.f)));
	
	CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, double(npc_physics::computeRiposteDamageMultiplier(false)), 1e-4);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(1.5, double(npc_physics::computeRiposteDamageMultiplier(true)), 1e-4);
}
