/*
 * Copyright 2026 Arx Reborn Contributors
 *
 * This file is part of Arx Reborn, a fork of Arx Libertatis.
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

#ifndef ARX_GAME_NPC_NPCPHYSICSMATH_H
#define ARX_GAME_NPC_NPCPHYSICSMATH_H

#include <algorithm>
#include <cmath>
#include <utility>

#include "math/Angle.h"
#include "math/Types.h"
#include "math/Vector.h"

namespace npc_physics {

[[nodiscard]] inline float signedAngleDiffDeg(float fromDeg, float toDeg) noexcept {
	float diff = std::fmod(toDeg - fromDeg, 360.f);
	if(diff > 180.f) {
		diff -= 360.f;
	} else if(diff < -180.f) {
		diff += 360.f;
	}
	return diff;
}

/*!
 * Sub-stepped semi-implicit Euler integration for a 2nd-order damped angular spring (FPS-independent across 30..300 FPS).
 */
inline void stepNpcAngularSpring(Vec3f & angle, Vec3f & velocity, float stiffness, float damping, float dtSec) noexcept {
	dtSec = glm::clamp(dtSec, 0.f, 0.05f);
	if(dtSec <= 0.f) {
		return;
	}
	if(glm::dot(angle, angle) <= 1e-5f && glm::dot(velocity, velocity) <= 1e-4f) {
		angle = Vec3f(0.f);
		velocity = Vec3f(0.f);
		return;
	}
	float remaining = dtSec;
	while(remaining > 0.f) {
		const float h = std::min(remaining, 0.004f);
		const Vec3f acc = -stiffness * angle - damping * velocity;
		velocity += acc * h;
		angle += velocity * h;
		remaining -= h;
	}
	angle = glm::clamp(angle, Vec3f(-12.f), Vec3f(12.f));
	if(glm::dot(angle, angle) < 1e-4f && glm::dot(velocity, velocity) < 1e-3f) {
		angle = Vec3f(0.f);
		velocity = Vec3f(0.f);
	}
}

/*!
 * Exponential knockback / forcedmove step (returns frame displacement and updates remaining forcedmove).
 */
[[nodiscard]] inline Vec3f stepNpcExponentialForcedMove(Vec3f & forcedMove, float decayRate, float dtSec) noexcept {
	dtSec = glm::clamp(dtSec, 0.f, 0.05f);
	if(dtSec <= 0.f) {
		return Vec3f(0.f);
	}
	const float len2 = glm::dot(forcedMove, forcedMove);
	if(len2 < 0.04f) {
		const Vec3f step = forcedMove;
		forcedMove = Vec3f(0.f);
		return step;
	}
	const float alpha = 1.f - std::exp(-decayRate * dtSec);
	const Vec3f step = forcedMove * alpha;
	forcedMove -= step;
	if(glm::dot(forcedMove, forcedMove) < 0.04f) {
		forcedMove = Vec3f(0.f);
	}
	return step;
}

/*!
 * Reflects a thrown object's particle velocity against an NPC cylinder normal.
 */
[[nodiscard]] inline Vec3f reflectThrownVelocityOnCylinder(const Vec3f & velocity, const Vec3f & npcPos,
                                                           float cylHeight, const Vec3f & hitPos) noexcept {
	Vec3f radial(hitPos.x - npcPos.x, 0.f, hitPos.z - npcPos.z);
	const float rLen2 = radial.x * radial.x + radial.z * radial.z;
	Vec3f normal = (rLen2 > 1e-4f) ? (radial * (1.f / std::sqrt(rLen2))) : Vec3f(0.f, -1.f, 0.f);
	if(hitPos.y < npcPos.y + cylHeight + 18.f) {
		normal = glm::normalize(normal + Vec3f(0.f, -0.65f, 0.f));
	}
	Vec3f out = velocity;
	const float t = glm::dot(normal, out);
	if(t < 0.f) {
		out -= normal * (2.f * t);
	} else {
		out.x = -out.x;
		out.z = -out.z;
	}
	return out * Vec3f(0.34f, 0.38f, 0.34f);
}

/*!
 * Computes target (yaw, pitch) bone offsets in degrees for an NPC looking at lookPos in Arx coordinates (+Y is down).
 */
[[nodiscard]] inline std::pair<float, float> computeNpcGazeYawPitch(const Vec3f & npcEye, float npcYawDeg,
                                                                    const Vec3f & lookPos, float maxYawDeg,
                                                                    float maxPitchDeg) noexcept {
	const float toYaw = MAKEANGLE(180.f + glm::degrees(getAngle(lookPos.x, lookPos.z, npcEye.x, npcEye.z)));
	const float yawDiff = signedAngleDiffDeg(MAKEANGLE(npcYawDeg), toYaw);
	if(std::abs(yawDiff) > 110.f) {
		return { 0.f, 0.f };
	}
	const float outYaw = glm::clamp(-yawDiff, -maxYawDeg, maxYawDeg);
	const float dx = lookPos.x - npcEye.x;
	const float dz = lookPos.z - npcEye.z;
	const float distXZ = std::sqrt(dx * dx + dz * dz);
	float outPitch = 0.f;
	if(distXZ > 18.f) {
		outPitch = glm::clamp(glm::degrees(std::atan2(lookPos.y - npcEye.y, distXZ)), -maxPitchDeg, maxPitchDeg);
	}
	return { outYaw, outPitch };
}

// ============================================================================
// Remaster First-Person Ballistic Jump, Air Control & Camera Landing Spring
// ============================================================================

inline constexpr float kJumpApexHeight = 135.f;     // Matches vanilla 130 units within +5 (zero sequence breaks)
inline constexpr float kJumpGravityUp = 0.0038f;    // units / ms^2 while ascending (+Y is down in Arx)
inline constexpr float kJumpGravityDown = 0.0044f;  // units / ms^2 while descending (crisp parabolic fall)
inline constexpr float kJumpGravityCut = 0.0082f;   // units / ms^2 when jump key is released early (short hop)
inline constexpr float kJumpMinHoldMs = 45.f;       // minimum ascent before variable jump cut engages
inline constexpr float kJumpCoyoteMs = 110.f;       // grace window after walking off a ledge
inline constexpr float kJumpBufferMs = 120.f;       // pre-landing jump input buffer window
inline constexpr float kMaxLedgeStepUp = 52.f;      // <= 55 vanilla ground step tolerance (safe crate/ledge lip assist)
inline constexpr float kAirDragPerMs = 0.0014f;     // gentle aerodynamic drag (vs vanilla 0.009 ground friction in air)
inline constexpr float kAirAccelPerMs2 = 0.0054f;   // responsive 360-degree air steering acceleration

[[nodiscard]] inline float jumpInitialVelocityY() noexcept {
	return -std::sqrt(2.f * kJumpGravityUp * kJumpApexHeight);
}

[[nodiscard]] inline float computeJumpGravity(float velY, bool holdingJump, float jumpElapsedMs) noexcept {
	if(velY < 0.f) {
		if(!holdingJump && jumpElapsedMs >= kJumpMinHoldMs && velY < -0.22f) {
			return kJumpGravityCut;
		}
		return kJumpGravityUp;
	}
	return kJumpGravityDown;
}

/*!
 * Frame-rate-independent midpoint ballistic vertical integration (sub-stepped at <= 4 ms).
 * Guarantees < 0.5 unit apex variance across 30 / 60 / 120 / 240 FPS.
 */
inline void stepBallisticJumpY(float & deltaY, float & velY, bool holdingJump,
                               float & jumpElapsedMs, float dtMs) noexcept {
	deltaY = 0.f;
	dtMs = glm::clamp(dtMs, 0.f, 200.f);
	float remaining = dtMs;
	while(remaining > 0.f) {
		const float h = std::min(remaining, 4.f);
		const float g = computeJumpGravity(velY, holdingJump, jumpElapsedMs);
		deltaY += (velY + 0.5f * g * h) * h;
		velY += g * h;
		jumpElapsedMs += h;
		remaining -= h;
	}
}

[[nodiscard]] inline float computeMaxAirSpeed(bool forward, bool backward, bool stealthOrCrouch) noexcept {
	if(stealthOrCrouch) {
		return 0.48f;
	}
	if(forward) {
		return 0.76f;
	}
	if(backward) {
		return 0.60f;
	}
	return 0.70f;
}

[[nodiscard]] inline Vec3f computeTakeoffHorizontalVelocity(const Vec3f & currentVelXZ,
                                                            const Vec3f & wishDirXZ,
                                                            float maxAirSpeed) noexcept {
	Vec3f vel(currentVelXZ.x, 0.f, currentVelXZ.z);
	const float wishLen2 = wishDirXZ.x * wishDirXZ.x + wishDirXZ.z * wishDirXZ.z;
	if(wishLen2 <= 1e-6f) {
		return vel;
	}
	const Vec3f dir = wishDirXZ * (1.f / std::sqrt(wishLen2));
	const float curAlong = vel.x * dir.x + vel.z * dir.z;
	const float targetTakeoff = maxAirSpeed * 0.94f;
	if(curAlong < targetTakeoff) {
		vel += dir * (targetTakeoff - std::max(0.f, curAlong) * 0.35f);
		const float spd = std::sqrt(vel.x * vel.x + vel.z * vel.z);
		const float cap = std::max(std::sqrt(currentVelXZ.x * currentVelXZ.x + currentVelXZ.z * currentVelXZ.z), maxAirSpeed);
		if(spd > cap && spd > 1e-5f) {
			vel *= (cap / spd);
		}
	}
	return vel;
}

/*!
 * Smooth 360-degree air control without bunny-hop speed escalation.
 */
inline void stepAirHorizontalVelocity(Vec3f & velXZ, const Vec3f & wishDirXZ,
                                      float maxAirSpeed, float dtMs) noexcept {
	dtMs = glm::clamp(dtMs, 0.f, 100.f);
	if(dtMs <= 0.f) {
		return;
	}
	velXZ.y = 0.f;
	const float prevSpeed = std::sqrt(velXZ.x * velXZ.x + velXZ.z * velXZ.z);
	const float wishLen2 = wishDirXZ.x * wishDirXZ.x + wishDirXZ.z * wishDirXZ.z;
	if(wishLen2 <= 1e-6f) {
		velXZ *= std::exp(-kAirDragPerMs * dtMs);
		if(glm::dot(velXZ, velXZ) < 1e-6f) {
			velXZ = Vec3f(0.f);
		}
		return;
	}
	const Vec3f dir = wishDirXZ * (1.f / std::sqrt(wishLen2));
	const Vec3f targetVel = dir * maxAirSpeed;
	const float blend = 1.f - std::exp(-(kAirAccelPerMs2 / std::max(maxAirSpeed, 0.1f)) * dtMs);
	velXZ = glm::mix(velXZ, targetVel, blend);
	const float newSpeed = std::sqrt(velXZ.x * velXZ.x + velXZ.z * velXZ.z);
	const float speedCap = std::max(prevSpeed, maxAirSpeed);
	if(newSpeed > speedCap && newSpeed > 1e-5f) {
		velXZ *= (speedCap / newSpeed);
	}
}

/*!
 * Preserves tangential horizontal velocity when sliding along walls in mid-air.
 */
[[nodiscard]] inline Vec3f projectHorizontalWallSlideVelocity(const Vec3f & prevVelXZ,
                                                              const Vec3f & actualDeltaXZ,
                                                              float dtMs) noexcept {
	if(dtMs <= 1e-4f) {
		return prevVelXZ;
	}
	const Vec3f realizedVel(actualDeltaXZ.x / dtMs, 0.f, actualDeltaXZ.z / dtMs);
	const float prevSpd2 = prevVelXZ.x * prevVelXZ.x + prevVelXZ.z * prevVelXZ.z;
	if(prevSpd2 <= 1e-6f) {
		return Vec3f(0.f);
	}
	const float realSpd = std::sqrt(realizedVel.x * realizedVel.x + realizedVel.z * realizedVel.z);
	const float prevSpd = std::sqrt(prevSpd2);
	if(realSpd < 1e-4f) {
		return Vec3f(0.f);
	}
	return realizedVel * (std::min(realSpd, prevSpd) / realSpd);
}

/*!
 * Critically-damped 1D vertical camera spring for landing knee-bend dip and ledge-step smoothing.
 */
inline void stepLandingCameraSpring(float & offsetY, float & velY, float dtSec) noexcept {
	dtSec = glm::clamp(dtSec, 0.f, 0.05f);
	if(dtSec <= 0.f) {
		return;
	}
	if(std::abs(offsetY) < 1e-3f && std::abs(velY) < 1e-2f) {
		offsetY = 0.f;
		velY = 0.f;
		return;
	}
	constexpr float kStiffness = 361.f; // omega_n = 19 rad/s (peak at ~53 ms, full settle in ~170 ms)
	constexpr float kDamping = 39.6f;   // zeta = 39.6 / (2 * 19) = 1.042 (critically damped, zero bounce)
	float remaining = dtSec;
	while(remaining > 0.f) {
		const float h = std::min(remaining, 0.004f);
		const float acc = -kStiffness * offsetY - kDamping * velY;
		velY += acc * h;
		offsetY += velY * h;
		remaining -= h;
	}
	offsetY = glm::clamp(offsetY, -56.f, 24.f);
	if(std::abs(offsetY) < 1e-3f && std::abs(velY) < 1e-2f) {
		offsetY = 0.f;
		velY = 0.f;
	}
}

// ============================================================================
// Prop (pbox) Mass, Two-Tier Full-Body Impact & Foot-Kick Physics
// ============================================================================

inline constexpr float kFullBodyPropImpulseThreshold = 115.f;
inline constexpr float kHeavyInterruptPropImpulseThreshold = 215.f;

/*!
 * Estimates normalized physical prop mass factor (0.45 .. 3.20) from 3D mesh surface area,
 * optional script item weight, and material class (2 = stone/metal, 1 = wood, -1 = light/glass, 0 = other).
 */
[[nodiscard]] inline float estimatePropMassFactor(float pboxSurface, float itemWeight, int materialClass) noexcept {
	const float surfaceNorm = glm::clamp(pboxSurface / 3600.f, 0.22f, 2.35f);
	const float weightBoost = (itemWeight > 0.f) ? glm::clamp(itemWeight * 0.22f, 0.f, 0.85f) : 0.f;
	float matScale = 1.0f;
	if(materialClass >= 2) {
		matScale = 1.42f;
	} else if(materialClass == 1) {
		matScale = 1.20f;
	} else if(materialClass < 0) {
		matScale = 0.82f;
	}
	return glm::clamp((0.44f + surfaceNorm * 0.74f + weightBoost) * matScale, 0.45f, 3.20f);
}

[[nodiscard]] inline float computePropEffectiveImpulse(const Vec3f & velocity, float massFactor) noexcept {
	return glm::length(velocity) * glm::clamp(massFactor, 0.35f, 3.5f);
}

[[nodiscard]] inline bool shouldTriggerFullBodyPropStagger(float effectiveImpulse) noexcept {
	return effectiveImpulse >= kFullBodyPropImpulseThreshold;
}

[[nodiscard]] inline float computePropKnockbackDistance(float effectiveImpulse, bool fullBodyStagger) noexcept {
	if(fullBodyStagger) {
		return glm::clamp(11.5f + effectiveImpulse * 0.038f, 15.f, 28.f);
	}
	return glm::clamp(2.5f + effectiveImpulse * 0.07f, 3.f, 11.f);
}

/*!
 * Computes physical 3D kick/nudge velocity imparted to a floor prop (stool, mug, stone, skull)
 * when a character walks or runs into it (+Y is down, negative Y gives slight ground clearance hop).
 */
[[nodiscard]] inline Vec3f computeFootKickPropVelocity(const Vec3f & moverVelXZ,
                                                       const Vec3f & moverToPropXZ,
                                                       float massFactor) noexcept {
	const float moverSpeedMs = std::sqrt(moverVelXZ.x * moverVelXZ.x + moverVelXZ.z * moverVelXZ.z);
	if(moverSpeedMs < 0.06f) {
		return Vec3f(0.f);
	}
	const Vec3f moveDir = Vec3f(moverVelXZ.x, 0.f, moverVelXZ.z) * (1.f / moverSpeedMs);
	const float radialLen2 = moverToPropXZ.x * moverToPropXZ.x + moverToPropXZ.z * moverToPropXZ.z;
	const Vec3f radialDir = (radialLen2 > 1e-4f)
	                        ? (Vec3f(moverToPropXZ.x, 0.f, moverToPropXZ.z) * (1.f / std::sqrt(radialLen2)))
	                        : moveDir;
	
	Vec3f kickDir = moveDir * 0.58f + radialDir * 0.42f;
	const float kickDirLen = std::sqrt(kickDir.x * kickDir.x + kickDir.z * kickDir.z);
	if(kickDirLen > 1e-4f) {
		kickDir *= (1.f / kickDirLen);
	} else {
		kickDir = moveDir;
	}
	
	const float invMass = 1.f / std::sqrt(glm::clamp(massFactor, 0.45f, 3.20f));
	// moverSpeedMs is ~0.20..0.38 units/ms when walking/running -> pbox speed ~75..185
	const float horizMag = glm::clamp((38.f + moverSpeedMs * 340.f) * invMass, 52.f, 195.f);
	const float upwardLift = -glm::clamp(horizMag * 0.19f, 12.f, 32.f);
	return Vec3f(kickDir.x * horizMag, upwardLift, kickDir.z * horizMag);
}

// ============================================================================
// First-Person Melee Hit Geometry & Critically-Damped Combat Camera Feel
// ============================================================================

/*!
 * Exact closest point on 3D triangle ABC to query point P (Christer Ericson Voronoi-region method).
 * Replaces 2002 single-vertex (face.vid[0]) distance check so sword contacts register accurately across faces.
 */
[[nodiscard]] inline Vec3f closestPointOnTriangle(const Vec3f & p, const Vec3f & a,
                                                  const Vec3f & b, const Vec3f & c) noexcept {
	const Vec3f ab = b - a;
	const Vec3f ac = c - a;
	const Vec3f ap = p - a;
	const float d1 = glm::dot(ab, ap);
	const float d2 = glm::dot(ac, ap);
	if(d1 <= 0.f && d2 <= 0.f) {
		return a;
	}
	
	const Vec3f bp = p - b;
	const float d3 = glm::dot(ab, bp);
	const float d4 = glm::dot(ac, bp);
	if(d3 >= 0.f && d4 <= d3) {
		return b;
	}
	
	const float vc = d1 * d4 - d3 * d2;
	if(vc <= 0.f && d1 >= 0.f && d3 <= 0.f) {
		const float v = d1 / std::max(d1 - d3, 1e-6f);
		return a + ab * v;
	}
	
	const Vec3f cp = p - c;
	const float d5 = glm::dot(ab, cp);
	const float d6 = glm::dot(ac, cp);
	if(d6 >= 0.f && d5 <= d6) {
		return c;
	}
	
	const float vb = d5 * d2 - d1 * d6;
	if(vb <= 0.f && d2 >= 0.f && d6 <= 0.f) {
		const float w = d2 / std::max(d2 - d6, 1e-6f);
		return a + ac * w;
	}
	
	const float va = d3 * d6 - d5 * d4;
	if(va <= 0.f && (d4 - d3) >= 0.f && (d5 - d6) >= 0.f) {
		const float w = (d4 - d3) / std::max((d4 - d3) + (d5 - d6), 1e-6f);
		return b + (c - b) * w;
	}
	
	const float denom = 1.f / std::max(va + vb + vc, 1e-6f);
	const float v = vb * denom;
	const float w = vc * denom;
	return a + ab * v + ac * w;
}

/*!
 * Computes 3-axis angular velocity impulse (deg/s: x=pitch, y=yaw, z=roll) for a first-person weapon swing.
 * strikeDir: 0 = left slash, 1 = right slash, 2 = overhead/up slash, 3 = forward/down thrust.
 */
[[nodiscard]] inline Vec3f computeSwingCameraImpulse(long strikeDir, float weightScale, float aimRatio) noexcept {
	const float charge = glm::clamp(0.55f + aimRatio * 0.65f, 0.55f, 1.30f) * glm::clamp(weightScale, 0.4f, 2.0f);
	switch(strikeDir) {
		case 0: // Left-to-right slash
			return Vec3f(8.f, -26.f, -18.f) * charge;
		case 1: // Right-to-left slash
			return Vec3f(8.f, 26.f, 18.f) * charge;
		case 2: // Overhead chop
			return Vec3f(30.f, 0.f, 6.f) * charge;
		default: // Forward thrust / underhand
			return Vec3f(-22.f, 0.f, -5.f) * charge;
	}
}

/*!
 * Critically-damped 3D angular spring for crisp, non-oscillating first-person combat camera punch (clamped <= 3.2 deg).
 */
inline void stepCombatCameraAngularSpring(Vec3f & angleDeg, Vec3f & velDegPerSec, float dtSec) noexcept {
	dtSec = glm::clamp(dtSec, 0.f, 0.05f);
	if(dtSec <= 0.f) {
		return;
	}
	if(glm::dot(angleDeg, angleDeg) < 1e-5f && glm::dot(velDegPerSec, velDegPerSec) < 1e-3f) {
		angleDeg = Vec3f(0.f);
		velDegPerSec = Vec3f(0.f);
		return;
	}
	constexpr float kStiffness = 576.f; // omega_n = 24 rad/s (peak at ~42 ms, full settle in ~140 ms)
	constexpr float kDamping = 50.4f;   // zeta = 1.05 (strictly non-oscillatory, zero motion sickness)
	float remaining = dtSec;
	while(remaining > 0.f) {
		const float h = std::min(remaining, 0.004f);
		const Vec3f acc = -kStiffness * angleDeg - kDamping * velDegPerSec;
		velDegPerSec += acc * h;
		angleDeg += velDegPerSec * h;
		remaining -= h;
	}
	angleDeg = glm::clamp(angleDeg, Vec3f(-3.2f), Vec3f(3.2f));
	if(glm::dot(angleDeg, angleDeg) < 1e-5f && glm::dot(velDegPerSec, velDegPerSec) < 1e-3f) {
		angleDeg = Vec3f(0.f);
		velDegPerSec = Vec3f(0.f);
	}
}

/*!
 * Applies a signed pitch offset (deg) to an Arx MAKEANGLE [0, 360) camera pitch
 * (where 0..74.9 is looking down and 301..360 is looking up) without wrapping 359° into +89°!
 */
[[nodiscard]] inline float applyClampedArxCameraPitchDeg(float baseArxPitchDeg, float deltaPitchDeg) noexcept {
	const float signedBase = signedAngleDiffDeg(0.f, MAKEANGLE(baseArxPitchDeg));
	const float clampedSigned = glm::clamp(signedBase + deltaPitchDeg, -62.f, 78.f);
	return MAKEANGLE(clampedSigned);
}

// ============================================================================
// v0.5 Combat Impact: Combat Kick [F] & Timed Parry / Riposte [V / MMB]
// ============================================================================

inline constexpr float kCombatKickRange = 175.f;
inline constexpr float kCombatKickMinCosHalfAngle = 0.72f; // ~44 deg half-cone
inline constexpr float kCombatKickMaxVertDelta = 115.f;
inline constexpr float kTimedParryMinCosHalfAngle = 0.1736f; // ~80 deg half-cone (front 160 deg)
inline constexpr float kRiposteDamageMultiplier = 1.50f;

/*!
 * Checks if a target position lies inside the player's forward combat kick cone.
 */
[[nodiscard]] inline bool isTargetInCombatKickCone(const Vec3f & playerPos, const Vec3f & playerFwdXZ,
                                                   const Vec3f & targetPos,
                                                   float maxRange = kCombatKickRange,
                                                   float minCosHalfAngle = kCombatKickMinCosHalfAngle) noexcept {
	if(std::abs(targetPos.y - playerPos.y) > kCombatKickMaxVertDelta) {
		return false;
	}
	const float dx = targetPos.x - playerPos.x;
	const float dz = targetPos.z - playerPos.z;
	const float dist2 = dx * dx + dz * dz;
	if(dist2 > maxRange * maxRange) {
		return false;
	}
	if(dist2 < 100.f) {
		return true; // Point-blank shove always connects
	}
	const float fwdLen2 = playerFwdXZ.x * playerFwdXZ.x + playerFwdXZ.z * playerFwdXZ.z;
	if(fwdLen2 <= 1e-6f) {
		return false;
	}
	const float invDist = 1.f / std::sqrt(dist2);
	const float invFwd = 1.f / std::sqrt(fwdLen2);
	const float dot = (dx * invDist) * (playerFwdXZ.x * invFwd) + (dz * invDist) * (playerFwdXZ.z * invFwd);
	return dot >= minCosHalfAngle;
}

/*!
 * Computes NPC knockback distance from a deliberate Combat Kick [F].
 * Boss-scale or high-HP enemies resist full knockback while regular enemies take a crisp step-back.
 */
[[nodiscard]] inline float computeCombatKickKnockback(bool isBossOrHeavy, float npcScale) noexcept {
	if(isBossOrHeavy) {
		return 14.f;
	}
	const float scaleInv = 1.f / glm::clamp(npcScale, 0.75f, 1.45f);
	return glm::clamp(48.f * scaleInv, 34.f, 58.f);
}

/*!
 * Computes physical launch velocity for a movable prop (stool, barrel, crate, skull) booted with Combat Kick [F].
 */
[[nodiscard]] inline Vec3f computeCombatKickPropVelocity(const Vec3f & kickDirXZ, float massFactor) noexcept {
	const float len2 = kickDirXZ.x * kickDirXZ.x + kickDirXZ.z * kickDirXZ.z;
	if(len2 <= 1e-6f) {
		return Vec3f(0.f);
	}
	const float invLen = 1.f / std::sqrt(len2);
	const float invMass = 1.f / std::sqrt(glm::clamp(massFactor, 0.45f, 3.20f));
	const float horizSpeed = glm::clamp(395.f * invMass, 220.f, 460.f);
	const float upLift = -glm::clamp(horizSpeed * 0.28f, 65.f, 130.f);
	return Vec3f(kickDirXZ.x * invLen * horizSpeed, upLift, kickDirXZ.z * invLen * horizSpeed);
}

/*!
 * Returns the active timed parry window duration in milliseconds (shield grants a slightly wider window).
 */
[[nodiscard]] inline float computeTimedParryWindowMs(bool hasShield) noexcept {
	return hasShield ? 330.f : 260.f;
}

/*!
 * Validates that an incoming melee attacker is within the player's front parrying arc (~160 deg).
 */
[[nodiscard]] inline bool isParryFacingAttacker(const Vec3f & playerPos, const Vec3f & playerFwdXZ,
                                                const Vec3f & attackerPos) noexcept {
	const float dx = attackerPos.x - playerPos.x;
	const float dz = attackerPos.z - playerPos.z;
	const float dist2 = dx * dx + dz * dz;
	if(dist2 < 100.f) {
		return true;
	}
	const float fwdLen2 = playerFwdXZ.x * playerFwdXZ.x + playerFwdXZ.z * playerFwdXZ.z;
	if(fwdLen2 <= 1e-6f) {
		return false;
	}
	const float invDist = 1.f / std::sqrt(dist2);
	const float invFwd = 1.f / std::sqrt(fwdLen2);
	const float dot = (dx * invDist) * (playerFwdXZ.x * invFwd) + (dz * invDist) * (playerFwdXZ.z * invFwd);
	return dot >= kTimedParryMinCosHalfAngle;
}

[[nodiscard]] inline float computeRiposteDamageMultiplier(bool isRiposteVulnerable) noexcept {
	return isRiposteVulnerable ? kRiposteDamageMultiplier : 1.0f;
}

} // namespace npc_physics

#endif // ARX_GAME_NPC_NPCPHYSICSMATH_H
