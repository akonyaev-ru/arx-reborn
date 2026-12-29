/*
 * Copyright 2011-2022 Arx Libertatis Team (see the AUTHORS file)
 * Copyright 2026 Arx Reborn Contributors (modified file: runtime NPC tactile physics & reactions)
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

#ifndef ARX_GAME_NPC_NPCPHYSICS_H
#define ARX_GAME_NPC_NPCPHYSICS_H

#include <array>

#include "core/TimeTypes.h"
#include "graphics/BaseGraphicsTypes.h"
#include "math/Types.h"

class Entity;
struct EERIE_3DOBJ;
struct Skeleton;

/*!
 * Runtime-only (non-serialized) tactile physics, gaze, and non-lethal doorway yield state for an NPC.
 * Stored inside IO_NPCDATA so binary save compatibility (SaveFormat v1.005) is 100% preserved.
 */
struct NpcRuntimePhysics {
	
	const EERIE_3DOBJ * cachedObj = nullptr;
	std::array<VertexGroupId, 4> boneGroups; // 0: head, 1: neck, 2: chest, 3: belt
	
	// Second-order damped angular spring (x = pitch, y = yaw, z = roll in degrees)
	Vec3f springAngle = Vec3f(0.f);
	Vec3f springVel = Vec3f(0.f);
	float springStiffness = 220.f;
	float springDamping = 24.f;
	
	// Smoothed vertical stare pitch and peaceful ambient gaze (degrees)
	float starePitch = 0.f;
	float ambientYaw = 0.f;
	float ambientPitch = 0.f;
	float alertLeanPitch = 0.f;
	
	// Throttled visibility check for peaceful ambient tracking (stealth-safe)
	GameInstant nextVisCheck;
	bool playerVisiblyDetected = false;
	
	// Temporary point of interest (e.g. thrown object bounce)
	Vec3f lookInterestPos = Vec3f(0.f);
	GameInstant lookInterestEnd;
	
	// Per-NPC reaction cooldowns & full-body prop stagger watchdog
	GameInstant dodgeCooldownEnd;
	GameInstant pboxReactCooldownEnd;
	GameInstant startleCooldownEnd;
	GameInstant fullBodyStaggerCooldownEnd;
	GameInstant propStaggerWatchdogEnd;
	GameInstant parryVulnerableEnd;
	bool propStaggerActive = false;
	bool hasImpactTurnTarget = false;
	float impactTurnTargetYaw = 0.f;
	
	// Elastic doorway yield leash for standing friendly/neutral NPCs
	bool hasYieldOrigin = false;
	Vec3f yieldOrigin = Vec3f(0.f);
	Vec3f lastExpectedPos = Vec3f(0.f);
	float playerPressMs = 0.f;
	float playerClearMs = 0.f;
	float yieldSideSign = 0.f;
	
};

bool isRemasterPhysicsEnabled() noexcept;

bool canPhysicallyDisplaceNpc(const Entity & npc) noexcept;
bool canProcedurallyAnimateNpc(const Entity & npc) noexcept;

void resetNpcRuntimePhysics(Entity & npc) noexcept;

bool trySafeNpcDisplacement(Entity & npc, const Vec3f & delta, float maxStepY = 18.f,
                            bool ignoreNpcCollisions = false, bool ignorePlayerCylinder = false);

void applyNpcHitImpulse(Entity & npc, const Vec3f & worldDirFromAttacker, const Vec3f * hitPos,
                        float power, bool blockedByArmor);

bool applyNpcCombatKick(Entity & npc, const Vec3f & kickDirXZ);
void applyNpcParryStagger(Entity & npc, const Vec3f & awayDirXZ);
bool isNpcParryVulnerable(const Entity & npc) noexcept;
bool consumeNpcParryVulnerability(Entity & npc) noexcept;
bool launchPropFromCombatKick(Entity & prop, const Entity & kicker, const Vec3f & kickDirXZ);

void notifyNpcThrownObjectImpact(Entity & npc, Entity & thrownItem, const Vec3f & hitPos, const Vec3f & velocity);

void applyNpcCrowdSeparation(Entity & source, Entity & target);

bool canNpcTacticallyDodge(Entity & npc);

void updateNpcStarePitch(Entity & npc, float dtMs);
void updateNpcRuntimePhysics(Entity & npc, float dtMs);
void updateDeadNpcMomentum(Entity & npc, float dtMs);
void updateFootPropInteractions(const Entity & mover, const Vec3f & feetPos,
                                const Vec3f & velXZPerMs, float moverRadius);

void applyNpcRuntimeBoneRotations(Entity & npc, Skeleton & skeleton);

#endif // ARX_GAME_NPC_NPCPHYSICS_H
