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

#include "game/npc/NpcPhysics.h"
#include "game/npc/NpcPhysicsMath.h"

#include <algorithm>
#include <cmath>

#include "animation/Animation.h"
#include "core/Config.h"
#include "core/Core.h"
#include "core/GameTime.h"
#include "game/Entity.h"
#include "game/EntityManager.h"
#include "game/Equipment.h"
#include "game/Item.h"
#include "game/NPC.h"
#include "game/Player.h"
#include "gui/Dragging.h"
#include "graphics/Math.h"
#include "graphics/data/Mesh.h"
#include "math/Angle.h"
#include "math/GtxFunctions.h"
#include "math/Random.h"
#include "physics/Collisions.h"
#include "physics/Physics.h"
#include "scene/GameSound.h"
#include "scene/Interactive.h"
#include "scene/Object.h"

namespace {

constexpr float kMaxForcedMoveMagnitude = 85.f;
constexpr float kMaxSingleStepDisplacement = 16.f;
constexpr float kYieldMaxRadius = 42.f;
constexpr float kYieldPressThresholdMs = 120.f;
constexpr float kYieldClearThresholdMs = 450.f;
constexpr float kCombatStrikeDodgeRange = 315.f; // STRIKE_DISTANCE (220) + 95

[[nodiscard]] Vec3f safeNormalizeXZ(const Vec3f & v, const Vec3f & fallback = Vec3f(0.f, 0.f, 1.f)) noexcept {
	Vec3f xz(v.x, 0.f, v.z);
	float len2 = xz.x * xz.x + xz.z * xz.z;
	if(len2 > 1e-6f) {
		return xz * (1.f / std::sqrt(len2));
	}
	return fallback;
}

[[nodiscard]] Vec3f clampVecLength(const Vec3f & v, float maxLen) noexcept {
	float len2 = glm::dot(v, v);
	if(len2 > maxLen * maxLen && len2 > 1e-6f) {
		return v * (maxLen / std::sqrt(len2));
	}
	return v;
}

[[nodiscard]] float signedAngleDiffDeg(float fromDeg, float toDeg) noexcept {
	return npc_physics::signedAngleDiffDeg(fromDeg, toDeg);
}

[[nodiscard]] bool isPlayerCurrentlyStriking() noexcept {
	Entity * playerIo = entities.player();
	if(!playerIo) {
		return false;
	}
	const AnimLayer & layer1 = playerIo->animlayer[1];
	if(!layer1.cur_anim) {
		return false;
	}
	WeaponType weapontype = ARX_EQUIPMENT_GetPlayerWeaponType();
	auto checkAnimSet = [&](AnimationNumber cycleBase, AnimationNumber strikeBase) {
		for(long j = 0; j < 4; j++) {
			if(player.m_strikeAimRatio > 300.f && layer1.cur_anim == playerIo->anims[cycleBase + j * 3]) {
				return true;
			}
			if(layer1.cur_anim == playerIo->anims[strikeBase + j * 3]) {
				return true;
			}
		}
		return false;
	};
	switch(weapontype) {
		case WEAPON_BARE:   return checkAnimSet(ANIM_BARE_STRIKE_LEFT_CYCLE, ANIM_BARE_STRIKE_LEFT);
		case WEAPON_DAGGER: return checkAnimSet(ANIM_DAGGER_STRIKE_LEFT_CYCLE, ANIM_DAGGER_STRIKE_LEFT);
		case WEAPON_1H:     return checkAnimSet(ANIM_1H_STRIKE_LEFT_CYCLE, ANIM_1H_STRIKE_LEFT);
		case WEAPON_2H:     return checkAnimSet(ANIM_2H_STRIKE_LEFT_CYCLE, ANIM_2H_STRIKE_LEFT);
		case WEAPON_BOW:    return layer1.cur_anim == playerIo->anims[ANIM_MISSILE_STRIKE];
	}
	return false;
}

void ensureRuntimeBoneGroups(Entity & npc) {
	NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	if(rt.cachedObj == npc.obj) {
		return;
	}
	rt.cachedObj = npc.obj;
	rt.boneGroups.fill(VertexGroupId());
	if(!npc.obj) {
		return;
	}
	rt.boneGroups[0] = EERIE_OBJECT_GetGroup(npc.obj, "head");
	rt.boneGroups[1] = EERIE_OBJECT_GetGroup(npc.obj, "neck");
	rt.boneGroups[2] = EERIE_OBJECT_GetGroup(npc.obj, "chest");
	rt.boneGroups[3] = EERIE_OBJECT_GetGroup(npc.obj, "belt");
}

[[nodiscard]] Vec3f getNpcEyePosition(const Entity & npc) noexcept {
	if(npc.obj && npc.obj->fastaccess.head_group_origin) {
		const auto idx = npc.obj->fastaccess.head_group_origin;
		if(size_t(idx) < npc.obj->vertexWorldPositions.size()) {
			const Vec3f & v = npc.obj->vertexWorldPositions[idx].v;
			if(isallfinite(v) && arx::distance2(v, npc.pos) < square(300.f)) {
				return v;
			}
		}
	}
	float h = std::abs(getEntityHeight(npc));
	return npc.pos - Vec3f(0.f, glm::clamp(h * 0.82f, 45.f, 155.f), 0.f);
}

[[nodiscard]] Vec3f getEntityLookTargetEye(const Entity & target) noexcept {
	if(&target == entities.player()) {
		// player.pos is already camera/head height in Arx (-Y is up, basePosition() is feet)
		return player.pos + Vec3f(0.f, 15.f, 0.f);
	}
	if(target.ioflags & IO_NPC) {
		return getNpcEyePosition(target);
	}
	return target.pos - Vec3f(0.f, 35.f, 0.f);
}

[[nodiscard]] int classifyPropMaterial(Material mat) noexcept {
	switch(mat) {
		case MATERIAL_METAL:
		case MATERIAL_STONE:
		case MATERIAL_WEAPON:
			return 2;
		case MATERIAL_WOOD:
		case MATERIAL_EARTH:
			return 1;
		case MATERIAL_GLASS:
		case MATERIAL_CLOTH:
			return -1;
		default:
			return 0;
	}
}

[[nodiscard]] bool isStandardStandingNpcAnim(const Entity & npc) noexcept {
	const AnimLayer & layer0 = npc.animlayer[0];
	if(!layer0.cur_anim) {
		return true;
	}
	if((layer0.flags & EA_FORCEPLAY) && !(layer0.flags & EA_ANIMEND)) {
		return false;
	}
	static const AnimationNumber kAllowedAnims[] = {
		ANIM_WAIT,
		ANIM_WAIT_SHORT,
		ANIM_WALK,
		ANIM_WALK2,
		ANIM_WALK3,
		ANIM_WALK_SNEAK,
		ANIM_RUN,
		ANIM_RUN2,
		ANIM_RUN3,
		ANIM_FIGHT_WAIT,
		ANIM_FIGHT_WALK_FORWARD,
		ANIM_FIGHT_WALK_BACKWARD,
		ANIM_FIGHT_STRAFE_LEFT,
		ANIM_FIGHT_STRAFE_RIGHT,
		ANIM_DEFAULT,
	};
	for(AnimationNumber num : kAllowedAnims) {
		if(npc.anims[num] && layer0.cur_anim == npc.anims[num]) {
			return true;
		}
	}
	return false;
}

void tryInterruptEnemyMeleeWindupOnHeavyProp(Entity & npc) {
	if(!(npc._npcdata->behavior & BEHAVIOUR_FIGHT) || npc._npcdata->weaponinhand <= 0) {
		return;
	}
	// Never interrupt boss-scale or high-HP bosses with thrown props
	if(npc.scale > 1.35f || npc._npcdata->lifePool.max >= 250.f) {
		return;
	}
	AnimLayer & layer1 = npc.animlayer[1];
	if(!layer1.cur_anim) {
		return;
	}
	long wtype = 0;
	if(npc._npcdata->weapontype & OBJECT_TYPE_2H) {
		wtype = ANIM_2H_READY_PART_1 - ANIM_1H_READY_PART_1;
	} else if(npc._npcdata->weapontype & OBJECT_TYPE_DAGGER) {
		wtype = ANIM_DAGGER_READY_PART_1 - ANIM_1H_READY_PART_1;
	} else if(!(npc._npcdata->weapontype & OBJECT_TYPE_1H)) {
		return;
	}
	const ANIM_HANDLE * readyAnim = npc.anims[ANIM_1H_WAIT + wtype];
	if(!readyAnim) {
		return;
	}
	for(size_t j = 0; j < 4; j++) {
		const ANIM_HANDLE * startAnim = npc.anims[ANIM_1H_STRIKE_LEFT_START + j * 3 + wtype];
		const ANIM_HANDLE * cycleAnim = npc.anims[ANIM_1H_STRIKE_LEFT_CYCLE + j * 3 + wtype];
		if(layer1.cur_anim == startAnim || layer1.cur_anim == cycleAnim) {
			changeAnimation(&npc, 1, const_cast<ANIM_HANDLE *>(readyAnim), EA_LOOP);
			return;
		}
	}
}

} // namespace

bool isRemasterPhysicsEnabled() noexcept {
	return config.input.remasterPhysics;
}

bool canPhysicallyDisplaceNpc(const Entity & npc) noexcept {
	if(!isRemasterPhysicsEnabled()) {
		return false;
	}
	if(!(npc.ioflags & IO_NPC) || !npc._npcdata || &npc == entities.player()) {
		return false;
	}
	if(npc.show != SHOW_FLAG_IN_SCENE || BLOCK_PLAYER_CONTROLS || npc.usepath != nullptr) {
		return false;
	}
	if(npc.ioflags & (IO_FREEZESCRIPT | IO_PHYSICAL_OFF | IO_NO_COLLISIONS | IO_INVULNERABILITY)) {
		return false;
	}
	const AnimLayer & layer0 = npc.animlayer[0];
	if(layer0.cur_anim && (layer0.flags & EA_FORCEPLAY) && !(layer0.flags & EA_ANIMEND)) {
		if(layer0.cur_anim != npc.anims[ANIM_HIT1]
		   && layer0.cur_anim != npc.anims[ANIM_HIT_SHORT]
		   && layer0.cur_anim != npc.anims[ANIM_DIE]) {
			return false;
		}
	}
	return true;
}

bool canProcedurallyAnimateNpc(const Entity & npc) noexcept {
	if(!isRemasterPhysicsEnabled()) {
		return false;
	}
	if(!(npc.ioflags & IO_NPC) || !npc._npcdata || &npc == entities.player() || !npc.obj) {
		return false;
	}
	if(npc.show != SHOW_FLAG_IN_SCENE || (npc.ioflags & IO_FREEZESCRIPT)) {
		return false;
	}
	if(npc._npcdata->lifePool.current <= 0.f) {
		return false;
	}
	return true;
}

void resetNpcRuntimePhysics(Entity & npc) noexcept {
	if((npc.ioflags & IO_NPC) && npc._npcdata) {
		npc._npcdata->runtimePhysics = NpcRuntimePhysics();
	}
}

bool trySafeNpcDisplacement(Entity & npc, const Vec3f & delta, float maxStepY,
                            bool ignoreNpcCollisions, bool ignorePlayerCylinder) {
	Vec3f stepXZ(delta.x, 0.f, delta.z);
	if(glm::dot(stepXZ, stepXZ) <= 1e-5f || !isallfinite(stepXZ)) {
		return false;
	}
	stepXZ = clampVecLength(stepXZ, kMaxSingleStepDisplacement);
	
	// Never push an NPC off valid floor geometry or onto lava
	EERIEPOLY * destPoly = CheckInPoly(npc.pos + Vec3f(stepXZ.x, -45.f, stepXZ.z));
	if(!destPoly) {
		return false;
	}
	EERIEPOLY * curPoly = CheckInPoly(npc.pos + Vec3f(0.f, -45.f, 0.f));
	if((destPoly->type & POLY_LAVA) && !(curPoly && (curPoly->type & POLY_LAVA))) {
		return false;
	}
	
	CollisionFlags flags = CFLAG_NPC;
	if(ignoreNpcCollisions) {
		flags |= CFLAG_NO_NPC_COLLIDE;
	}
	
	// RAII guard to temporarily exclude player's cylinder when a friendly NPC slides tangentially around the player
	struct ScopedPlayerNoCol {
		Entity * p = nullptr;
		 EntityFlags saved = 0;
		explicit ScopedPlayerNoCol(bool enable) {
			if(enable && entities.player()) {
				p = entities.player();
				saved = p->ioflags;
				p->ioflags |= IO_NO_COLLISIONS;
			}
		}
		~ScopedPlayerNoCol() {
			if(p) {
				p->ioflags = saved;
			}
		}
	} playerColGuard(ignorePlayerCylinder);
	
	IO_PHYSICS testPhys = npc.physics;
	testPhys.cyl = getEntityCylinder(npc);
	testPhys.startpos = npc.pos;
	testPhys.targetpos = npc.pos + stepXZ;
	
	if(!ARX_COLLISION_Move_Cylinder(&testPhys, &npc, 18.f, flags | CFLAG_JUST_TEST)) {
		return false;
	}
	if(glm::abs(testPhys.cyl.origin.y - npc.pos.y) > maxStepY) {
		return false;
	}
	if(arx::distance2(getXZ(testPhys.cyl.origin), getXZ(npc.pos)) < 0.02f) {
		return false;
	}
	
	const Vec3f savedPos = npc.pos;
	IO_PHYSICS realPhys = npc.physics;
	realPhys.cyl = getEntityCylinder(npc);
	realPhys.startpos = npc.pos;
	realPhys.targetpos = npc.pos + stepXZ;
	
	if(!ARX_COLLISION_Move_Cylinder(&realPhys, &npc, 18.f, flags)) {
		return false;
	}
	if(glm::abs(realPhys.cyl.origin.y - savedPos.y) > maxStepY) {
		npc.physics.cyl = getEntityCylinder(npc);
		return false;
	}
	
	npc.pos = realPhys.cyl.origin;
	npc.physics.cyl = getEntityCylinder(npc);
	npc.requestRoomUpdate = true;
	return true;
}

void applyNpcHitImpulse(Entity & npc, const Vec3f & worldDirFromAttacker, const Vec3f * hitPos,
                        float power, bool blockedByArmor) {
	if(!canProcedurallyAnimateNpc(npc)) {
		return;
	}
	NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	
	const Vec3f npcFwd = angleToVectorXZ(npc.angle.getYaw());
	const Vec3f dirXZ = safeNormalizeXZ(worldDirFromAttacker, -npcFwd);
	
	// fwdDot < 0 when struck from the front -> negative pitch snaps chest/head backward
	const float fwdDot = glm::dot(dirXZ, npcFwd);
	const float sideCross = dirXZ.x * npcFwd.z - dirXZ.z * npcFwd.x;
	
	float heightBias = 1.f;
	if(hitPos) {
		const float relY = (npc.pos.y - hitPos->y) / std::max(std::abs(getEntityHeight(npc)), 60.f);
		heightBias = glm::clamp(0.75f + relY * 0.45f, 0.65f, 1.35f);
	}
	
	if(blockedByArmor) {
		// Overdamped crisp metallic brace (zeta > 1.05 -> zero bobblehead oscillation)
		rt.springStiffness = 400.f;
		rt.springDamping = 44.f;
		const float impulseMag = glm::clamp(18.f + power * 2.2f, 22.f, 75.f) * heightBias;
		rt.springVel.x += fwdDot * impulseMag;
		rt.springVel.y += sideCross * (impulseMag * 0.40f);
		rt.springVel.z += sideCross * (impulseMag * 0.35f);
		
		if(canPhysicallyDisplaceNpc(npc)) {
			const float pushMag = glm::clamp(1.4f + power * 0.18f, 1.4f, 7.5f);
			npc.forcedmove = clampVecLength(npc.forcedmove + dirXZ * pushMag, kMaxForcedMoveMagnitude);
		}
	} else {
		// Critically damped hit absorb (zeta ~ 1.04 -> single natural recoil, zero wobble)
		rt.springStiffness = 340.f;
		rt.springDamping = 38.5f;
		const float impulseMag = glm::clamp(38.f + power * 4.5f, 45.f, 145.f) * heightBias;
		rt.springVel.x += fwdDot * impulseMag;
		rt.springVel.y += sideCross * (impulseMag * 0.45f);
		rt.springVel.z += sideCross * (impulseMag * 0.40f);
	}
	
	rt.springVel = glm::clamp(rt.springVel, Vec3f(-240.f), Vec3f(240.f));
}

bool applyNpcCombatKick(Entity & npc, const Vec3f & kickDirXZ) {
	if(!isRemasterPhysicsEnabled() || !(npc.ioflags & IO_NPC) || !npc._npcdata || &npc == entities.player()) {
		return false;
	}
	if(npc.show != SHOW_FLAG_IN_SCENE || npc._npcdata->lifePool.current <= 0.f || (npc.ioflags & IO_INVULNERABILITY)) {
		return false;
	}
	
	NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	const GameInstant now = g_gameTime.now();
	const Vec3f npcBackDir = -angleToVectorXZ(npc.angle.getYaw());
	const Vec3f dirXZ = safeNormalizeXZ(kickDirXZ, npcBackDir);
	const bool isBossOrHeavy = (npc.scale > 1.35f || npc._npcdata->lifePool.max >= 250.f);
	
	// Procedural torso jolt regardless of stagger cooldown
	applyNpcHitImpulse(npc, dirXZ, &npc.pos, isBossOrHeavy ? 14.f : 28.f, false);
	
	// Interrupt melee windup on regular enemies
	if(!isBossOrHeavy) {
		tryInterruptEnemyMeleeWindupOnHeavyProp(npc);
	}
	
	// Knockback along kick vector (clamped by safe displacement inside updateNpcRuntimePhysics)
	if(canPhysicallyDisplaceNpc(npc)) {
		const float knock = npc_physics::computeCombatKickKnockback(isBossOrHeavy, npc.scale);
		npc.forcedmove = clampVecLength(npc.forcedmove + dirXZ * knock, kMaxForcedMoveMagnitude);
	}
	
	// Trigger full-body stagger animation when allowed (non-boss, off cooldown, not mid-spell)
	ANIM_HANDLE * staggerAnim = npc.anims[ANIM_HIT_SHORT];
	if(!staggerAnim) {
		staggerAnim = npc.anims[ANIM_HIT1];
	}
	if(!isBossOrHeavy && staggerAnim && canPhysicallyDisplaceNpc(npc)
	   && now >= rt.fullBodyStaggerCooldownEnd
	   && npc.spellcast_data.castingspell == SPELL_NONE
	   && isStandardStandingNpcAnim(npc)) {
		AnimLayer & layer0 = npc.animlayer[0];
		AcquireLastAnim(&npc);
		FinishAnim(&npc, layer0.cur_anim);
		npc.lastmove = Vec3f(0.f);
		ANIM_Set(layer0, staggerAnim);
		layer0.flags |= EA_FORCEPLAY | EA_STATICANIM;
		rt.propStaggerActive = true;
		rt.propStaggerWatchdogEnd = now + 750ms;
		rt.fullBodyStaggerCooldownEnd = now + 1500ms;
	}
	
	return true;
}

void applyNpcParryStagger(Entity & npc, const Vec3f & awayDirXZ) {
	if(!isRemasterPhysicsEnabled() || !(npc.ioflags & IO_NPC) || !npc._npcdata || &npc == entities.player()) {
		return;
	}
	if(npc.show != SHOW_FLAG_IN_SCENE || npc._npcdata->lifePool.current <= 0.f) {
		return;
	}
	
	NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	const GameInstant now = g_gameTime.now();
	const Vec3f dirXZ = safeNormalizeXZ(awayDirXZ, -angleToVectorXZ(npc.angle.getYaw()));
	const bool isBossOrHeavy = (npc.scale > 1.35f || npc._npcdata->lifePool.max >= 250.f);
	
	// Open a 1.8 s Riposte vulnerability window on the parried attacker
	rt.parryVulnerableEnd = now + 1800ms;
	
	// Strong deflected torso recoil + step-back
	applyNpcHitImpulse(npc, dirXZ, &npc.pos, 32.f, true);
	tryInterruptEnemyMeleeWindupOnHeavyProp(npc);
	if(canPhysicallyDisplaceNpc(npc)) {
		const float knock = isBossOrHeavy ? 14.f : 32.f;
		npc.forcedmove = clampVecLength(npc.forcedmove + dirXZ * knock, kMaxForcedMoveMagnitude);
	}
	
	ANIM_HANDLE * staggerAnim = npc.anims[ANIM_HIT_SHORT];
	if(!staggerAnim) {
		staggerAnim = npc.anims[ANIM_HIT1];
	}
	if(!isBossOrHeavy && staggerAnim && canPhysicallyDisplaceNpc(npc)
	   && npc.spellcast_data.castingspell == SPELL_NONE) {
		AnimLayer & layer0 = npc.animlayer[0];
		AcquireLastAnim(&npc);
		FinishAnim(&npc, layer0.cur_anim);
		npc.lastmove = Vec3f(0.f);
		ANIM_Set(layer0, staggerAnim);
		layer0.flags |= EA_FORCEPLAY | EA_STATICANIM;
		rt.propStaggerActive = true;
		rt.propStaggerWatchdogEnd = now + 780ms;
		rt.fullBodyStaggerCooldownEnd = now + 1100ms;
	}
}

bool isNpcParryVulnerable(const Entity & npc) noexcept {
	if(!isRemasterPhysicsEnabled() || !(npc.ioflags & IO_NPC) || !npc._npcdata) {
		return false;
	}
	return g_gameTime.now() < npc._npcdata->runtimePhysics.parryVulnerableEnd;
}

bool consumeNpcParryVulnerability(Entity & npc) noexcept {
	if(!isNpcParryVulnerable(npc)) {
		return false;
	}
	npc._npcdata->runtimePhysics.parryVulnerableEnd = 0;
	return true;
}

bool launchPropFromCombatKick(Entity & prop, const Entity & kicker, const Vec3f & kickDirXZ) {
	if(!isRemasterPhysicsEnabled() || &prop == &kicker || &prop == g_draggedEntity || !prop.obj || !prop.obj->pbox) {
		return false;
	}
	if(!(prop.ioflags & IO_MOVABLE) || (prop.ioflags & (IO_FIX | IO_GOLD | IO_NO_COLLISIONS))) {
		return false;
	}
	PHYSICS_BOX_DATA & pbox = *prop.obj->pbox;
	const float massFactor = npc_physics::estimatePropMassFactor(
		pbox.surface, prop.weight, classifyPropMaterial(prop.material));
	const Vec3f kickVel = npc_physics::computeCombatKickPropVelocity(kickDirXZ, massFactor);
	if(glm::dot(kickVel, kickVel) < 1.f) {
		return false;
	}
	
	prop.no_collide = kicker.index();
	prop.gameFlags &= ~GFLAG_NOCOMPUTATION;
	if(pbox.active != 1) {
		EERIE_PHYSICS_BOX_Launch(prop.obj, prop.pos, prop.angle, Vec3f(0.f));
	} else {
		pbox.stopcount = 0;
	}
	for(PhysicsParticle & particle : pbox.vert) {
		particle.velocity = clampVecLength(particle.velocity * 0.25f + kickVel, 460.f);
	}
	
	ARX_SOUND_PlayCollision(prop.material, MATERIAL_FLESH, 0.92f, 1.f, prop.pos, &prop);
	prop.soundtime = g_gameTime.now() + 220ms;
	return true;
}

void notifyNpcThrownObjectImpact(Entity & npc, Entity & thrownItem, const Vec3f & hitPos, const Vec3f & velocity) {
	if(!isRemasterPhysicsEnabled() || !(npc.ioflags & IO_NPC) || !npc._npcdata) {
		return;
	}
	if(npc._npcdata->lifePool.current <= 0.f) {
		return;
	}
	
	const float speed = glm::length(velocity);
	if(speed < 18.f) {
		return;
	}
	
	NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	const GameInstant now = g_gameTime.now();
	if(now < rt.pboxReactCooldownEnd) {
		return;
	}
	rt.pboxReactCooldownEnd = now + 340ms;
	
	const float pboxSurface = (thrownItem.obj && thrownItem.obj->pbox) ? thrownItem.obj->pbox->surface : 1600.f;
	const float itemWeight = thrownItem.weight;
	const float massFactor = npc_physics::estimatePropMassFactor(
		pboxSurface, itemWeight, classifyPropMaterial(thrownItem.material));
	const float effectiveImpulse = npc_physics::computePropEffectiveImpulse(velocity, massFactor);
	
	const Vec3f npcBackDir = -angleToVectorXZ(npc.angle.getYaw());
	const Vec3f velDirXZ = safeNormalizeXZ(velocity, npcBackDir);
	const Vec3f radialDirXZ = safeNormalizeXZ(npc.pos - hitPos, velDirXZ);
	const Vec3f impactDir = safeNormalizeXZ(velDirXZ * 0.58f + radialDirXZ * 0.42f, radialDirXZ);
	
	ANIM_HANDLE * staggerAnim = npc.anims[ANIM_HIT_SHORT];
	if(!staggerAnim && effectiveImpulse >= 260.f) {
		staggerAnim = npc.anims[ANIM_HIT1];
	}
	const bool canFullStagger = npc_physics::shouldTriggerFullBodyPropStagger(effectiveImpulse)
		&& staggerAnim != nullptr
		&& canPhysicallyDisplaceNpc(npc)
		&& now >= rt.fullBodyStaggerCooldownEnd
		&& npc.spellcast_data.castingspell == SPELL_NONE
		&& isStandardStandingNpcAnim(npc);
	
	if(canFullStagger) {
		// Tier 2: Full-body authored stagger animation (EA_STATICANIM) + unmistakable physical step-back (15..28 units)
		AnimLayer & layer0 = npc.animlayer[0];
		AcquireLastAnim(&npc);
		FinishAnim(&npc, layer0.cur_anim);
		npc.lastmove = Vec3f(0.f);
		ANIM_Set(layer0, staggerAnim);
		layer0.flags |= EA_FORCEPLAY | EA_STATICANIM;
		
		rt.propStaggerActive = true;
		rt.propStaggerWatchdogEnd = now + 850ms;
		const bool isFighting = (npc._npcdata->behavior & BEHAVIOUR_FIGHT) != 0;
		rt.fullBodyStaggerCooldownEnd = now + (isFighting ? 2200ms : 1450ms);
		
		if(effectiveImpulse >= npc_physics::kHeavyInterruptPropImpulseThreshold) {
			tryInterruptEnemyMeleeWindupOnHeavyProp(npc);
		}
		
		const float knockback = npc_physics::computePropKnockbackDistance(effectiveImpulse, true);
		npc.forcedmove = clampVecLength(npc.forcedmove + impactDir * knockback, kMaxForcedMoveMagnitude);
		
		// Subtle secondary head/neck whip decaying into the full-body stagger
		const float syntheticPower = glm::clamp(effectiveImpulse * 0.032f, 4.f, 14.f);
		applyNpcHitImpulse(npc, impactDir, &hitPos, syntheticPower, false);
	} else {
		// Tier 1: Protected pose (sitting/casting/cooldown) or light glance -> crisp procedural flinch + safe nudge
		const float syntheticPower = glm::clamp(effectiveImpulse * 0.075f, 4.f, 24.f);
		applyNpcHitImpulse(npc, impactDir, &hitPos, syntheticPower, false);
		if(canPhysicallyDisplaceNpc(npc) && effectiveImpulse >= 32.f) {
			const float nudge = npc_physics::computePropKnockbackDistance(effectiveImpulse, false);
			npc.forcedmove = clampVecLength(npc.forcedmove + impactDir * nudge, kMaxForcedMoveMagnitude);
		}
	}
	
	// Peaceful / idle NPC turns head AND smoothly pivots body toward where the thrown prop came from
	Vec3f lookTarget = hitPos - impactDir * 65.f;
	if(entities.player() && closerThan(player.basePosition(), npc.pos, 480.f)) {
		lookTarget = getEntityLookTargetEye(*entities.player());
	}
	rt.lookInterestPos = lookTarget;
	rt.lookInterestEnd = now + 3000ms;
	
	if(!(npc._npcdata->behavior & (BEHAVIOUR_FIGHT | BEHAVIOUR_FLEE | BEHAVIOUR_NONE))
	   && npc._npcdata->pathfind.listnb <= 0 && effectiveImpulse >= 65.f) {
		const Vec3f sourcePos = (entities.player() && closerThan(player.basePosition(), npc.pos, 480.f))
		                        ? player.basePosition()
		                        : (npc.pos - impactDir * 100.f);
		const float towardSourceYaw = MAKEANGLE(180.f + glm::degrees(getAngle(sourcePos.x, sourcePos.z, npc.pos.x, npc.pos.z)));
		const float diff = signedAngleDiffDeg(MAKEANGLE(npc.angle.getYaw()), towardSourceYaw);
		if(std::abs(diff) > 12.f) {
			const float turnFraction = (effectiveImpulse >= npc_physics::kFullBodyPropImpulseThreshold) ? 0.78f : 0.48f;
			rt.impactTurnTargetYaw = MAKEANGLE(npc.angle.getYaw() + diff * turnFraction);
			rt.hasImpactTurnTarget = true;
		}
	}
	
	// Emit AI audible stimulus so thrown rocks/stools can distract guards in stealth without triggering SM_OUCH aggro
	if(speed > 26.f) {
		const float factor = glm::clamp(1.0f + effectiveImpulse * 0.0045f,
		                                ARX_NPC_AUDIBLE_FACTOR_MIN, 2.6f);
		spawnAudibleSound(hitPos, thrownItem, factor);
	}
}

void applyNpcCrowdSeparation(Entity & source, Entity & target) {
	if(!canPhysicallyDisplaceNpc(source) || !canPhysicallyDisplaceNpc(target)) {
		return;
	}
	if(source._npcdata->lifePool.current <= 0.f || target._npcdata->lifePool.current <= 0.f) {
		return;
	}
	// Separate two combat NPCs pursuing the same target so they peel left/right instead of jamming doorways
	if(!(source._npcdata->behavior & BEHAVIOUR_FIGHT) || !(target._npcdata->behavior & BEHAVIOUR_FIGHT)) {
		return;
	}
	if(source.targetinfo != target.targetinfo || !source.targetinfo) {
		return;
	}
	
	const Vec3f between = safeNormalizeXZ(source.pos - target.pos, Vec3f(1.f, 0.f, 0.f));
	Vec3f toGoal = angleToVectorXZ(source.angle.getYaw());
	if(const Entity * goal = entities.get(source.targetinfo)) {
		toGoal = safeNormalizeXZ(goal->pos - source.pos, toGoal);
	}
	const Vec3f tangent(-toGoal.z, 0.f, toGoal.x);
	const float side = (glm::dot(between, tangent) >= 0.f) ? 1.f : -1.f;
	
	const Vec3f sep = safeNormalizeXZ(between * 0.55f + tangent * (side * 0.85f));
	const float dtScale = glm::clamp(g_framedelay * 0.05f, 0.25f, 1.8f);
	source.forcedmove = clampVecLength(source.forcedmove + sep * (2.2f * dtScale), 28.f);
	target.forcedmove = clampVecLength(target.forcedmove - sep * (2.2f * dtScale), 28.f);
}

bool canNpcTacticallyDodge(Entity & npc) {
	if(!isRemasterPhysicsEnabled()) {
		return isPlayerCurrentlyStriking();
	}
	if(!(npc.ioflags & IO_NPC) || !npc._npcdata || !entities.player()) {
		return false;
	}
	if(!isPlayerCurrentlyStriking()) {
		return false;
	}
	if(!(npc._npcdata->behavior & BEHAVIOUR_FIGHT) || (npc._npcdata->behavior & BEHAVIOUR_FLEE)) {
		return false;
	}
	if(npc.targetinfo != EntityHandle_Player || entities.player()->invisibility > 0.f) {
		return false;
	}
	
	const GameInstant now = g_gameTime.now();
	NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	if(now < rt.dodgeCooldownEnd) {
		return false;
	}
	
	const Vec3f playerBase = player.basePosition();
	const float dist2 = arx::distance2(npc.pos, playerBase);
	if(dist2 > square(kCombatStrikeDodgeRange) || glm::abs(npc.pos.y - playerBase.y) > 190.f) {
		return false;
	}
	
	// Require NPC to actually face the player within front 190-degree arc and have detected them (or be in melee contact)
	const float targetYaw = MAKEANGLE(180.f + glm::degrees(getAngle(playerBase.x, playerBase.z, npc.pos.x, npc.pos.z)));
	const float angleDiff = glm::abs(signedAngleDiffDeg(MAKEANGLE(npc.angle.getYaw()), targetYaw));
	if(angleDiff > 95.f) {
		return false;
	}
	if(!npc._npcdata->detect && dist2 > square(175.f)) {
		return false;
	}
	
	// Individual randomized cooldown prevents multiple enemies from dodging on the exact same frame
	const auto cooldownMs = std::chrono::milliseconds(Random::get(820, 1380));
	rt.dodgeCooldownEnd = now + cooldownMs;
	return true;
}

void updateNpcStarePitch(Entity & npc, float dtMs) {
	if(!canProcedurallyAnimateNpc(npc)) {
		return;
	}
	NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	const float dtSec = glm::clamp(dtMs * 0.001f, 0.f, 0.1f);
	
	float desiredPitch = 0.f;
	if(const Entity * target = entities.get(npc.targetinfo)) {
		const Vec3f npcEye = getNpcEyePosition(npc);
		const Vec3f targetEye = getEntityLookTargetEye(*target);
		const float distXZ = glm::length(getXZ(targetEye - npcEye));
		if(distXZ > 18.f && distXZ < 900.f) {
			desiredPitch = glm::clamp(glm::degrees(std::atan2(targetEye.y - npcEye.y, distXZ)), -24.f, 24.f);
		}
	}
	const float blend = 1.f - std::exp(-8.5f * dtSec);
	rt.starePitch += (desiredPitch - rt.starePitch) * blend;
}

void updateNpcRuntimePhysics(Entity & npc, float dtMs) {
	if(!(npc.ioflags & IO_NPC) || !npc._npcdata) {
		return;
	}
	NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	if(!isRemasterPhysicsEnabled()) {
		rt = NpcRuntimePhysics();
		return;
	}
	
	const float dtSec = glm::clamp(dtMs * 0.001f, 0.f, 0.05f);
	if(dtSec <= 0.f || g_gameTime.isPaused()) {
		return;
	}
	
	// 1. Sub-stepped 2nd-order damped angular spring (FPS-independent across 30..300 FPS)
	npc_physics::stepNpcAngularSpring(rt.springAngle, rt.springVel, rt.springStiffness, rt.springDamping, dtSec);
	
	if(npc._npcdata->lifePool.current <= 0.f) {
		rt.springAngle = Vec3f(0.f);
		rt.springVel = Vec3f(0.f);
		rt.starePitch = 0.f;
		rt.ambientYaw = 0.f;
		rt.ambientPitch = 0.f;
		rt.alertLeanPitch = 0.f;
		return;
	}
	
	const Behaviour behavior = npc._npcdata->behavior;
	AnimLayer & layer0 = npc.animlayer[0];
	const GameInstant now = g_gameTime.now();
	
	// Watchdog recovery for prop-triggered ANIM_HIT_SHORT so no model can ever stay stuck in stagger
	if(rt.propStaggerActive) {
		if(layer0.cur_anim != npc.anims[ANIM_HIT_SHORT] && layer0.cur_anim != npc.anims[ANIM_HIT1]) {
			rt.propStaggerActive = false;
		} else if((layer0.flags & EA_ANIMEND) || now >= rt.propStaggerWatchdogEnd) {
			rt.propStaggerActive = false;
			const bool startAtBeginning = (behavior & BEHAVIOUR_FRIENDLY) != 0;
			ANIM_HANDLE * recoverAnim = (behavior & BEHAVIOUR_FIGHT) ? npc.anims[ANIM_FIGHT_WAIT] : npc.anims[ANIM_WAIT];
			if(recoverAnim) {
				changeAnimation(&npc, recoverAnim, 0, startAtBeginning);
			}
		}
	}
	
	const bool inForcePlay = layer0.cur_anim && (layer0.flags & EA_FORCEPLAY) && !(layer0.flags & EA_ANIMEND);
	const bool inFullHitOrDie = layer0.cur_anim
		&& (layer0.cur_anim == npc.anims[ANIM_HIT1]
		    || layer0.cur_anim == npc.anims[ANIM_HIT_SHORT]
		    || layer0.cur_anim == npc.anims[ANIM_DIE]);
	if(inFullHitOrDie) {
		// Authored hit/death animation is already driving spine & head — decay procedural spring fast so they don't stack
		const float fastDecay = std::exp(-18.f * dtSec);
		rt.springAngle *= fastDecay;
		rt.springVel *= fastDecay;
		
		// ManageNPCMovement_End returns early during ANIM_HIT1 / ANIM_HIT_SHORT before draining forcedmove!
		// Drain forcedmove here so both sword hits and thrown stools physically knock the NPC back during the stagger.
		if(glm::dot(npc.forcedmove, npc.forcedmove) > 0.01f && canPhysicallyDisplaceNpc(npc)) {
			const Vec3f step = npc_physics::stepNpcExponentialForcedMove(npc.forcedmove, 13.5f, dtSec);
			if(trySafeNpcDisplacement(npc, step, 18.f)) {
				if(rt.hasYieldOrigin) {
					rt.lastExpectedPos = npc.pos;
				}
			} else {
				npc.forcedmove = Vec3f(0.f);
			}
		}
	}
	const bool isPeaceful = !(behavior & (BEHAVIOUR_FIGHT | BEHAVIOUR_FLEE | BEHAVIOUR_NONE));
	
	// Smooth reactive body yaw pivot toward thrown-prop impact direction for idle peaceful NPCs
	if(rt.hasImpactTurnTarget) {
		if(!isPeaceful || inForcePlay || npc._npcdata->pathfind.listnb > 0 || !canPhysicallyDisplaceNpc(npc)) {
			if(!inFullHitOrDie) {
				rt.hasImpactTurnTarget = false;
			}
		} else {
			const float diff = signedAngleDiffDeg(MAKEANGLE(npc.angle.getYaw()), rt.impactTurnTargetYaw);
			if(std::abs(diff) <= 2.5f) {
				npc.angle.setYaw(rt.impactTurnTargetYaw);
				rt.hasImpactTurnTarget = false;
			} else {
				const float maxStep = 210.f * dtSec;
				npc.angle.setYaw(MAKEANGLE(npc.angle.getYaw() + glm::clamp(diff, -maxStep, maxStep)));
			}
		}
	}
	
	// Running/fighting NPCs also physically kick movable floor props out of their path
	if(dtMs > 0.f && (behavior & (BEHAVIOUR_FIGHT | BEHAVIOUR_FLEE))) {
		const Vec3f npcVelMs((npc.pos.x - npc.lastpos.x) / dtMs, 0.f, (npc.pos.z - npc.lastpos.z) / dtMs);
		if(npcVelMs.x * npcVelMs.x + npcVelMs.z * npcVelMs.z > 0.12f * 0.12f) {
			updateFootPropInteractions(npc, npc.pos, npcVelMs, getEntityRadius(npc));
		}
	}
	
	if(!(behavior & BEHAVIOUR_STARE_AT)) {
		rt.starePitch *= std::exp(-7.f * dtSec);
		if(std::abs(rt.starePitch) < 0.01f) {
			rt.starePitch = 0.f;
		}
	}
	
	// 2. Peaceful 3D ambient gaze + stealth check + non-verbal reaction to drawn/swung weapon
	float targetAmbYaw = 0.f;
	float targetAmbPitch = 0.f;
	float targetAlertLean = 0.f;
	float gazeSpeed = 5.5f;
	
	Entity * playerIo = entities.player();
	if(isPeaceful && !inForcePlay && canProcedurallyAnimateNpc(npc) && playerIo && player.lifePool.current > 0.f) {
		const Vec3f npcEye = getNpcEyePosition(npc);
		bool hasLookTarget = false;
		Vec3f lookPos(0.f);
		bool lookingAtArmedPlayer = false;
		
		if(now < rt.lookInterestEnd) {
			lookPos = rt.lookInterestPos;
			hasLookTarget = true;
			gazeSpeed = 9.5f;
		} else {
			const Vec3f playerBase = player.basePosition();
			const float dist2 = arx::distance2(npc.pos, playerBase);
			if(dist2 < square(340.f) && playerIo->invisibility <= 0.f) {
				const Vec3f playerEye = getEntityLookTargetEye(*playerIo);
				const float toPlayerYaw = MAKEANGLE(180.f + glm::degrees(getAngle(playerEye.x, playerEye.z, npc.pos.x, npc.pos.z)));
				const float yawDiff = signedAngleDiffDeg(MAKEANGLE(npc.angle.getYaw()), toPlayerYaw);
				
				// Respect stealth & darkness identically to CheckNPCEx
				const bool stealthVisible = (CURRENT_PLAYER_COLOR > GetPlayerStealth()
				                             || player.torch != nullptr
				                             || dist2 < square(125.f));
				if(std::abs(yawDiff) <= 105.f && stealthVisible) {
					if(now >= rt.nextVisCheck) {
						rt.nextVisCheck = now + 160ms;
						Vec3f hit(0.f);
						rt.playerVisiblyDetected = IO_Visible(npcEye, playerEye, &hit) || closerThan(hit, playerEye, 28.f);
					}
					if(rt.playerVisiblyDetected) {
						lookPos = playerEye;
						hasLookTarget = true;
						if((player.Interface & INTER_COMBATMODE) && dist2 < square(225.f)) {
							lookingAtArmedPlayer = true;
							gazeSpeed = 8.0f;
							targetAlertLean = -1.8f;
							if(isPlayerCurrentlyStriking() && dist2 < square(205.f)
							   && std::abs(yawDiff) < 85.f && now >= rt.startleCooldownEnd) {
								rt.startleCooldownEnd = now + 850ms;
								rt.springStiffness = 340.f;
								rt.springDamping = 38.5f;
								rt.springVel.x = std::clamp(rt.springVel.x - 65.f, -180.f, 180.f);
							}
						}
					}
				} else {
					rt.playerVisiblyDetected = false;
				}
			}
		}
		
		if(hasLookTarget && !(behavior & BEHAVIOUR_STARE_AT)) {
			const float maxYaw = lookingAtArmedPlayer ? 32.f : 28.f;
			auto [yawOut, pitchOut] = npc_physics::computeNpcGazeYawPitch(npcEye, npc.angle.getYaw(), lookPos, maxYaw, 16.f);
			targetAmbYaw = yawOut;
			targetAmbPitch = pitchOut;
		}
	}
	
	const float gazeBlend = 1.f - std::exp(-gazeSpeed * dtSec);
	rt.ambientYaw += (targetAmbYaw - rt.ambientYaw) * gazeBlend;
	rt.ambientPitch += (targetAmbPitch - rt.ambientPitch) * gazeBlend;
	rt.alertLeanPitch += (targetAlertLean - rt.alertLeanPitch) * (1.f - std::exp(-6.f * dtSec));
	if(std::abs(rt.ambientYaw) < 0.01f) rt.ambientYaw = 0.f;
	if(std::abs(rt.ambientPitch) < 0.01f) rt.ambientPitch = 0.f;
	if(std::abs(rt.alertLeanPitch) < 0.01f) rt.alertLeanPitch = 0.f;
	
	// 3. Elastic doorway yield leash (R_max = 42 units) for standing peaceful NPCs
	const bool eligibleForYield = canPhysicallyDisplaceNpc(npc)
		&& isPeaceful
		&& !(behavior & (BEHAVIOUR_MOVE_TO | BEHAVIOUR_WANDER_AROUND | BEHAVIOUR_LOOK_FOR | BEHAVIOUR_HIDE | BEHAVIOUR_GO_HOME))
		&& npc._npcdata->pathfind.listnb <= 0
		&& (layer0.cur_anim == npc.anims[ANIM_WAIT] || layer0.cur_anim == nullptr);
	
	if(!eligibleForYield || !playerIo) {
		rt.hasYieldOrigin = false;
		rt.playerPressMs = 0.f;
		rt.playerClearMs = 0.f;
		rt.yieldSideSign = 0.f;
		return;
	}
	
	// If an external ASL script teleported or moved the NPC, release the leash immediately
	if(rt.hasYieldOrigin && arx::distance2(npc.pos, rt.lastExpectedPos) > square(10.f)) {
		rt.hasYieldOrigin = false;
		rt.playerPressMs = 0.f;
		rt.playerClearMs = 0.f;
		rt.yieldSideSign = 0.f;
	}
	
	const Vec3f playerBase = player.basePosition();
	const float contactDist = getEntityRadius(npc) + getEntityRadius(*playerIo) + 15.f;
	const Vec3f fromPlayer = npc.pos - playerBase;
	const float distXZ = glm::length(getXZ(fromPlayer));
	const bool sameFloor = glm::abs(npc.pos.y - playerBase.y) < 135.f;
	
	const Vec2f playerMoveXZ = getXZ(playerIo->move);
	const Vec2f toNpcXZ = getXZ(fromPlayer);
	const bool playerMovingToward = (glm::dot(playerMoveXZ, toNpcXZ) > 0.02f) || (distXZ < contactDist - 7.f);
	
	if(sameFloor && distXZ < contactDist && playerMovingToward) {
		rt.playerPressMs += dtMs;
		rt.playerClearMs = 0.f;
		
		if(rt.playerPressMs >= kYieldPressThresholdMs) {
			if(!rt.hasYieldOrigin) {
				rt.hasYieldOrigin = true;
				rt.yieldOrigin = npc.pos;
				rt.lastExpectedPos = npc.pos;
			}
			
			const Vec3f pushAway = safeNormalizeXZ(fromPlayer, angleToVectorXZ(player.angle.getYaw()));
			const Vec3f playerFwd = angleToVectorXZ(player.angle.getYaw());
			const Vec3f lateral(-playerFwd.z, 0.f, playerFwd.x);
			
			if(rt.yieldSideSign == 0.f) {
				rt.yieldSideSign = (glm::dot(pushAway, lateral) >= 0.f) ? 1.f : -1.f;
			}
			
			const float stepLen = std::min(74.f * dtSec, 11.f);
			const float curDistToPlayer2 = arx::distance2(getXZ(npc.pos), getXZ(playerBase));
			auto tryYieldDir = [&](const Vec3f & dir) -> bool {
				const Vec3f candidate = npc.pos + dir * stepLen;
				if(glm::length(getXZ(candidate - rt.yieldOrigin)) > kYieldMaxRadius) {
					return false;
				}
				// Never step closer into the player's center, only slide tangentially around/away from their shoulder
				if(arx::distance2(getXZ(candidate), getXZ(playerBase)) + 1.f < curDistToPlayer2) {
					return false;
				}
				if(trySafeNpcDisplacement(npc, dir * stepLen, 14.f, false, true)) {
					rt.lastExpectedPos = npc.pos;
					return true;
				}
				return false;
			};
			
			const Vec3f sidePrimary = safeNormalizeXZ(lateral * rt.yieldSideSign * 0.82f + pushAway * 0.57f);
			const Vec3f sideAlt = safeNormalizeXZ(lateral * (-rt.yieldSideSign) * 0.82f + pushAway * 0.57f);
			if(!tryYieldDir(sidePrimary)) {
				if(tryYieldDir(sideAlt)) {
					rt.yieldSideSign = -rt.yieldSideSign;
				} else {
					tryYieldDir(pushAway);
				}
			}
		}
	} else {
		rt.playerPressMs = std::max(0.f, rt.playerPressMs - dtMs * 2.f);
		if(rt.hasYieldOrigin && distXZ > contactDist + 14.f) {
			rt.playerClearMs += dtMs;
			if(rt.playerClearMs >= kYieldClearThresholdMs) {
				const Vec3f toOrigin = rt.yieldOrigin - npc.pos;
				const float remDist = glm::length(getXZ(toOrigin));
				if(remDist <= 2.5f) {
					rt.hasYieldOrigin = false;
					rt.playerClearMs = 0.f;
					rt.yieldSideSign = 0.f;
				} else {
					const Vec3f step = safeNormalizeXZ(toOrigin) * std::min(remDist, 62.f * dtSec);
					if(trySafeNpcDisplacement(npc, step, 14.f, false, false)) {
						rt.lastExpectedPos = npc.pos;
					} else if(rt.playerClearMs > 2400.f) {
						rt.hasYieldOrigin = false;
						rt.playerClearMs = 0.f;
						rt.yieldSideSign = 0.f;
					}
				}
			}
		}
	}
}

void updateDeadNpcMomentum(Entity & npc, float dtMs) {
	if(!isRemasterPhysicsEnabled() || !(npc.ioflags & IO_NPC) || !npc._npcdata) {
		return;
	}
	if(glm::dot(npc.forcedmove, npc.forcedmove) <= 0.02f) {
		npc.forcedmove = Vec3f(0.f);
		return;
	}
	if(BLOCK_PLAYER_CONTROLS || (npc.ioflags & IO_FREEZESCRIPT) || npc.usepath != nullptr) {
		npc.forcedmove = Vec3f(0.f);
		return;
	}
	
	const AnimLayer & layer0 = npc.animlayer[0];
	if(!layer0.cur_anim || layer0.cur_anim != npc.anims[ANIM_DIE] || (layer0.flags & EA_ANIMEND)) {
		npc.forcedmove = Vec3f(0.f);
		return;
	}
	
	const float dtSec = glm::clamp(dtMs * 0.001f, 0.f, 0.05f);
	if(dtSec <= 0.f) {
		return;
	}
	
	npc.forcedmove = clampVecLength(npc.forcedmove, 65.f);
	const Vec3f step = npc_physics::stepNpcExponentialForcedMove(npc.forcedmove, 11.f, dtSec);
	
	if(!trySafeNpcDisplacement(npc, step, 16.f, true)) {
		npc.forcedmove = Vec3f(0.f);
	}
}

void updateFootPropInteractions(const Entity & mover, const Vec3f & feetPos,
                                const Vec3f & velXZPerMs, float moverRadius) {
	if(!isRemasterPhysicsEnabled()) {
		return;
	}
	const float speed2 = velXZPerMs.x * velXZPerMs.x + velXZPerMs.z * velXZPerMs.z;
	if(speed2 < 0.08f * 0.08f) {
		return;
	}
	
	const GameInstant now = g_gameTime.now();
	for(const auto & entry : treatio) {
		if(entry.show != SHOW_FLAG_IN_SCENE || !entry.io) {
			continue;
		}
		Entity & prop = *entry.io;
		if(&prop == &mover || &prop == g_draggedEntity || !prop.obj || !prop.obj->pbox) {
			continue;
		}
		// Kick/nudge only physical world props (IO_MOVABLE: stools, mugs, rocks, skulls, buckets, severed limbs),
		// never quest keys, notes, rings, gold, or tabletop items above floor level.
		if(!(prop.ioflags & IO_MOVABLE) || (prop.ioflags & (IO_FIX | IO_GOLD | IO_NO_COLLISIONS))) {
			continue;
		}
		if(std::abs(prop.pos.y - feetPos.y) > 42.f) {
			continue;
		}
		
		PHYSICS_BOX_DATA & pbox = *prop.obj->pbox;
		const float contactRadius = moverRadius + glm::clamp(pbox.radius, 8.f, 28.f) + 6.f;
		const Vec3f toProp(prop.pos.x - feetPos.x, 0.f, prop.pos.z - feetPos.z);
		const float dist2 = toProp.x * toProp.x + toProp.z * toProp.z;
		if(dist2 > contactRadius * contactRadius) {
			continue;
		}
		// Only kick props in the forward hemisphere of movement
		if(dist2 > 9.f && (toProp.x * velXZPerMs.x + toProp.z * velXZPerMs.z) < -0.01f) {
			continue;
		}
		// Per-prop kick cooldown so a rolling stool isn't machine-gunned every single frame
		if(pbox.active == 1 && now < prop.soundtime + 220ms) {
			continue;
		}
		
		const float itemWeight = prop.weight;
		const float massFactor = npc_physics::estimatePropMassFactor(
			pbox.surface, itemWeight, classifyPropMaterial(prop.material));
		const Vec3f kickVel = npc_physics::computeFootKickPropVelocity(velXZPerMs, toProp, massFactor);
		if(glm::dot(kickVel, kickVel) < 1.f) {
			continue;
		}
		
		prop.no_collide = mover.index();
		prop.gameFlags &= ~GFLAG_NOCOMPUTATION;
		if(pbox.active != 1) {
			EERIE_PHYSICS_BOX_Launch(prop.obj, prop.pos, prop.angle, Vec3f(0.f));
		} else {
			pbox.stopcount = 0;
		}
		for(PhysicsParticle & particle : pbox.vert) {
			particle.velocity = clampVecLength(particle.velocity * 0.35f + kickVel, 225.f);
		}
		
		if(now > prop.soundtime) {
			Material floorMat = MATERIAL_STONE;
			if(EERIEPOLY * ep = CheckInPoly(prop.pos + Vec3f(0.f, -20.f, 0.f))) {
				if(ep->type & POLY_WOOD) floorMat = MATERIAL_WOOD;
				else if(ep->type & POLY_METAL) floorMat = MATERIAL_METAL;
				else if(ep->type & POLY_EARTH) floorMat = MATERIAL_EARTH;
			}
			const float vol = glm::clamp(glm::length(kickVel) * 0.0045f, 0.25f, 0.78f);
			ARX_SOUND_PlayCollision(prop.material, floorMat, vol, 1.f, prop.pos, &prop);
			prop.soundtime = now + 260ms;
			prop.soundcount = std::min<short>(prop.soundcount + 1, 4);
		}
	}
}

void applyNpcRuntimeBoneRotations(Entity & npc, Skeleton & skeleton) {
	if(!isRemasterPhysicsEnabled() || !(npc.ioflags & IO_NPC) || !npc._npcdata || &npc == entities.player()) {
		return;
	}
	if(npc._npcdata->lifePool.current <= 0.f) {
		return;
	}
	const NpcRuntimePhysics & rt = npc._npcdata->runtimePhysics;
	const bool hasStare = (npc._npcdata->behavior & BEHAVIOUR_STARE_AT) != 0;
	const float gazePitch = hasStare ? rt.starePitch : rt.ambientPitch;
	const float gazeYaw = hasStare ? 0.f : rt.ambientYaw;
	
	const bool anyRotation = (std::abs(gazePitch) > 0.02f)
		|| (std::abs(gazeYaw) > 0.02f)
		|| (std::abs(rt.alertLeanPitch) > 0.02f)
		|| (glm::dot(rt.springAngle, rt.springAngle) > 1e-4f);
	if(!anyRotation) {
		return;
	}
	
	ensureRuntimeBoneGroups(npc);
	
	// Keep rigid 1-bone-per-vertex FTL meshes distortion-free:
	// zero belt offset, minimal chest offset (so arms/weapons don't hinge wildly), natural head + neck tracking
	const std::array<Anglef, 4> offsets = {
		// 0: head
		Anglef(glm::clamp(gazePitch * 0.70f + rt.springAngle.x * 0.55f, -20.f, 20.f),
		       glm::clamp(gazeYaw * 0.70f + rt.springAngle.y * 0.55f, -32.f, 32.f),
		       glm::clamp(rt.springAngle.z * 0.45f, -10.f, 10.f)),
		// 1: neck
		Anglef(glm::clamp(gazePitch * 0.30f + rt.alertLeanPitch * 0.40f + rt.springAngle.x * 0.35f, -14.f, 14.f),
		       glm::clamp(gazeYaw * 0.30f + rt.springAngle.y * 0.35f, -18.f, 18.f),
		       glm::clamp(rt.springAngle.z * 0.30f, -8.f, 8.f)),
		// 2: chest (subtle <= 4.5 deg absorb only — prevents rigid FTL arm swing distortion)
		Anglef(glm::clamp(rt.alertLeanPitch * 0.60f + rt.springAngle.x * 0.35f, -4.5f, 4.5f),
		       glm::clamp(rt.springAngle.y * 0.25f, -4.5f, 4.5f),
		       glm::clamp(rt.springAngle.z * 0.30f, -4.5f, 4.5f)),
		// 3: belt (untouched so waist seam & pelvis never tear)
		Anglef(0.f, 0.f, 0.f)
	};
	
	for(size_t k = 0; k < offsets.size(); k++) {
		const VertexGroupId group = rt.boneGroups[k];
		if(!group || size_t(group) >= skeleton.bones.size()) {
			continue;
		}
		const Anglef & a = offsets[k];
		if(std::abs(a.getPitch()) < 0.01f && std::abs(a.getYaw()) < 0.01f && std::abs(a.getRoll()) < 0.01f) {
			continue;
		}
		skeleton.bones[group].init.quat = skeleton.bones[group].init.quat * angleToQuatForExtraRotation(a);
	}
}
