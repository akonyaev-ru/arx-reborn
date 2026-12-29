/*
 * Copyright 2026 Arx Reborn Contributors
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

#include "gui/hud/MagicWheel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/Config.h"
#include "core/Core.h"
#include "core/GameTime.h"
#include "core/Localisation.h"
#include "game/EntityManager.h"
#include "game/Player.h"
#include "game/Spells.h"
#include "game/magic/Precast.h"
#include "game/magic/SpellData.h"
#include "graphics/Color.h"
#include "graphics/Draw.h"
#include "graphics/DrawLine.h"
#include "graphics/Renderer.h"
#include "graphics/data/TextureContainer.h"
#include "graphics/font/Font.h"
#include "gui/Interface.h"
#include "gui/Notification.h"
#include "gui/Speech.h"
#include "gui/Text.h"
#include "input/GamepadMath.h"
#include "input/Input.h"
#include "math/Rectangle.h"
#include "scene/GameSound.h"

MagicWheelGui g_magicWheelGui;
bool g_forceMagicWheel = false;

namespace {

std::vector<SpellType> collectKnownPlayerSpells() {
	std::vector<SpellType> result;
	result.reserve(32);
	for(size_t i = 0; i < SPELL_TYPES_COUNT; i++) {
		const SPELL_ICON & icon = spellicons[i];
		if(icon.spellid == SPELL_NONE || icon.bSecret || !icon.tc) {
			continue;
		}
		if(player.hasAllRunes(icon.symbols)) {
			result.push_back(icon.spellid);
		}
	}
	std::stable_sort(result.begin(), result.end(), [](SpellType a, SpellType b) {
		return spellicons[a].level < spellicons[b].level;
	});
	return result;
}

void drawCenteredText(Font * font, float centerX, float y, std::string_view text, Color color) {
	if(!font || text.empty()) {
		return;
	}
	const Font::TextSize ts = font->getTextSize(text);
	const int tx = int(std::round(centerX - float(ts.width()) * 0.5f)) - ts.start();
	const int ty = int(std::round(y));
	font->draw(tx + 1, ty + 1, text, Color(8, 10, 14, color.a));
	font->draw(tx, ty, text, color);
}

void drawRadialRing(const Vec2f & center, float radius, int segments, Color color) {
	for(int i = 0; i < segments; i++) {
		const float a0 = (glm::two_pi<float>() * float(i)) / float(segments);
		const float a1 = (glm::two_pi<float>() * float(i + 1)) / float(segments);
		const Vec2f p0(center.x + std::sin(a0) * radius, center.y - std::cos(a0) * radius);
		const Vec2f p1(center.x + std::sin(a1) * radius, center.y - std::cos(a1) * radius);
		drawLine(p0, p1, 0.003f, color);
	}
}

void launchWheelSpell(SpellType typ) {
	if(typ == SPELL_NONE || !entities.player()) {
		return;
	}
	const float cost = ARX_SPELLS_GetManaCost(typ, player.spellLevel());
	if(player.manaPool.current < cost) {
		ARX_SOUND_PlaySFX(g_snd.MAGIC_FIZZLE);
		notification_add("player_cantcast");
		ARX_SPEECH_AddSpeech(*entities.player(), "player_cantcast", ANIM_TALK_NEUTRAL);
		return;
	}
	if(player.Interface & INTER_COMBATMODE) {
		WILLRETURNTOCOMBATMODE = true;
		ARX_INTERFACE_setCombatMode(COMBAT_MODE_OFF);
	}
	ARX_SPELLS_Launch(typ, *entities.player(), 0, -1, nullptr, GameDuration::ofRaw(-1));
	GInput->rumbleGamepad(0.20f, 0.45f, 110);
}

void precastWheelSpell(SpellType typ) {
	if(typ == SPELL_NONE || !entities.player()) {
		return;
	}
	ARX_SPELLS_Precast_Add(typ, long(player.spellLevel()), 0, 0);
	ARX_SOUND_PlayInterface(g_snd.BOOK_PAGE_TURN, 1.12f);
	if(size_t(typ) < SPELL_TYPES_COUNT && !spellicons[typ].name.empty()) {
		const bool isRu = (config.interface.language.compare(0, 2, "ru") == 0);
		std::string msg = isRu ? "В прекаст: " : "Precast: ";
		msg += getLocalised(spellicons[typ].name);
		notification_add(std::move(msg));
	}
	GInput->rumbleGamepad(0.12f, 0.30f, 70);
}

} // namespace

void MagicWheelGui::reset() {
	m_open = false;
	m_page = 0;
	m_selectedIndex = -1;
	m_mouseAimOffset = Vec2f(0.f);
}

void MagicWheelGui::updateAndDraw() {
	if(!config.interface.remasterQoL || !entities.player() || player.lifePool.current <= 0.f
	   || BLOCK_PLAYER_CONTROLS || g_gameTime.isPaused()) {
		reset();
		return;
	}
	if((player.Interface & INTER_PLAYERBOOK) && !(player.Interface & INTER_COMBATMODE)) {
		reset();
		return;
	}
	
	const bool heldNow = g_forceMagicWheel
		|| GInput->actionPressed(CONTROLS_CUST_MAGIC_WHEEL)
		|| GInput->isGamepadWheelHeld();
	
	const std::vector<SpellType> known = collectKnownPlayerSpells();
	constexpr size_t kMaxSlotsPerPage = 8;
	const gamepad_math::RadialPageSlice pageSlice = gamepad_math::selectMagicWheelPageSlice(
		known.size(), m_page, kMaxSlotsPerPage);
	m_page = pageSlice.clampedPage;
	
	if(!heldNow) {
		if(m_open && m_selectedIndex >= 0 && size_t(m_selectedIndex) < pageSlice.pageCount) {
			const SpellType chosen = known[pageSlice.pageStart + size_t(m_selectedIndex)];
			launchWheelSpell(chosen);
		}
		m_open = false;
		m_selectedIndex = -1;
		m_mouseAimOffset = Vec2f(0.f);
		return;
	}
	
	if(!m_open) {
		m_open = true;
		m_mouseAimOffset = Vec2f(0.f);
		m_selectedIndex = (pageSlice.pageCount > 0 && g_forceMagicWheel) ? 0 : -1;
		ARX_SOUND_PlayInterface(g_snd.BOOK_OPEN, 1.25f);
	}
	
	// Page switching via mouse wheel or Gamepad D-Pad Left/Right
	int pageDelta = GInput->consumeGamepadWheelPageDelta();
	const int wheelDir = GInput->getMouseWheelDir();
	if(wheelDir != 0) {
		pageDelta += (wheelDir > 0) ? -1 : 1;
	}
	if(pageDelta != 0 && pageSlice.totalPages > 1) {
		const size_t n = pageSlice.totalPages;
		m_page = (m_page + n + size_t((pageDelta % int(n)) + int(n))) % n;
		ARX_SOUND_PlayInterface(g_snd.BOOK_PAGE_TURN, 1.05f);
	}
	const gamepad_math::RadialPageSlice activeSlice = gamepad_math::selectMagicWheelPageSlice(
		known.size(), m_page, kMaxSlotsPerPage);
	m_page = activeSlice.clampedPage;
	
	const Vec2f center = Vec2f(g_size.center());
	const float uiScale = std::max(1.f, float(g_size.height()) / 1080.f);
	const float ringRadius = 196.f * uiScale;
	const float slotSize = 64.f * uiScale;
	
	// Aim vector: gamepad stick if active, else mouse offset (supports both relative mouselook & cursor mode)
	if(GInput->isGamepadWheelHeld()) {
		const Vec2f gpAxis = GInput->getGamepadWheelAxis();
		const int slice = gamepad_math::computeRadialWheelSlice(gpAxis, activeSlice.pageCount, 0.28f);
		if(slice >= 0) {
			m_selectedIndex = slice;
		}
	} else if(!g_forceMagicWheel) {
		if(PLAYER_MOUSELOOK_ON || (player.Interface & INTER_COMBATMODE)) {
			m_mouseAimOffset += GInput->getRelativeMouseMovement() * 1.15f;
			const float maxOff = ringRadius * 1.15f;
			const float len = glm::length(m_mouseAimOffset);
			if(len > maxOff && len > 1e-4f) {
				m_mouseAimOffset *= (maxOff / len);
			}
		} else {
			m_mouseAimOffset = Vec2f(DANAEMouse) - center;
		}
		m_selectedIndex = gamepad_math::computeRadialWheelSlice(
			m_mouseAimOffset, activeSlice.pageCount, 34.f * uiScale);
	}
	
	// Right-click or Gamepad X binds hovered spell directly into Precast [1][2][3]
	const bool precastPressed = GInput->consumeGamepadWheelPrecastPress() || eeMouseDown2();
	if(precastPressed && m_selectedIndex >= 0 && size_t(m_selectedIndex) < activeSlice.pageCount) {
		precastWheelSpell(known[activeSlice.pageStart + size_t(m_selectedIndex)]);
	}
	
	// Render dark-gold arcane radial wheel
	UseRenderState blendState(render2D().blend(BlendSrcAlpha, BlendInvSrcAlpha));
	const float outerBox = ringRadius + slotSize * 0.92f;
	const Rectf backdropRect(center.x - outerBox, center.y - outerBox,
	                         center.x + outerBox, center.y + outerBox);
	const Color backdropCol(10, 12, 18, 168);
	EERIEDrawFill2DRectDegrad(backdropRect.topLeft(), backdropRect.bottomRight(), 0.006f, backdropCol, backdropCol);
	drawLineRectangle(backdropRect, 0.005f, Color(196, 158, 84, 120));
	
	drawRadialRing(center, ringRadius, 48, Color(216, 178, 98, 145));
	drawRadialRing(center, ringRadius * 0.56f, 36, Color(165, 134, 74, 110));
	
	const float spellLvl = player.spellLevel();
	Font * titleFont = hFontInGame ? hFontInGame : hFontDebug;
	Font * smallFont = hFontDebug ? hFontDebug : hFontInGame;
	const bool isRu = (config.interface.language.compare(0, 2, "ru") == 0);
	
	if(activeSlice.pageCount == 0) {
		drawCenteredText(titleFont, center.x, center.y - 16.f * uiScale,
		                 isRu ? "Нет изученных заклинаний" : "No known spells",
		                 Color(225, 210, 178));
		return;
	}
	
	for(size_t i = 0; i < activeSlice.pageCount; i++) {
		const SpellType st = known[activeSlice.pageStart + i];
		const SPELL_ICON & icon = spellicons[st];
		const bool selected = (int(i) == m_selectedIndex);
		const float cost = ARX_SPELLS_GetManaCost(st, spellLvl);
		const bool canAfford = (player.manaPool.current >= cost);
		
		const Vec2f slotCenter = gamepad_math::computeRadialSlotPosition(
			center, ringRadius, i, activeSlice.pageCount);
		const float half = (selected ? slotSize * 0.58f : slotSize * 0.50f);
		const Rectf slotRect(slotCenter.x - half, slotCenter.y - half,
		                     slotCenter.x + half, slotCenter.y + half);
		
		if(selected) {
			drawLine(center, slotCenter, 0.004f,
			         canAfford ? Color(248, 214, 122, 210) : Color(235, 96, 86, 210));
		}
		
		const Color slotBg = selected ? Color(34, 40, 54, 235) : Color(16, 20, 28, 215);
		const Color slotBorder = selected
			? (canAfford ? Color(255, 222, 128, 255) : Color(245, 98, 86, 255))
			: (canAfford ? Color(175, 146, 86, 175) : Color(150, 72, 72, 165));
		EERIEDrawFill2DRectDegrad(slotRect.topLeft(), slotRect.bottomRight(), 0.005f, slotBg, slotBg);
		drawLineRectangle(slotRect, 0.003f, slotBorder);
		
		if(icon.tc) {
			const float pad = 5.f * uiScale;
			const Rectf iconRect(slotRect.left + pad, slotRect.top + pad,
			                     slotRect.right - pad, slotRect.bottom - pad);
			const Color iconTint = canAfford
				? (selected ? Color(255, 248, 225) : Color(216, 222, 232))
				: Color(185, 86, 86);
			EERIEDrawBitmap(iconRect, 0.004f, icon.tc, iconTint);
		}
	}
	
	// Center medallion summary (use crisp monospace/HUD fonts with zero overlap)
	Font * labelFont = hFontDebug ? hFontDebug : titleFont;
	const float labelH = labelFont ? float(labelFont->getLineHeight()) : (20.f * uiScale);
	const float gap = 6.f * uiScale;
	
	// Dark inner hub plate so text is ultra-legible over any dungeon wall
	const float hubW = ringRadius * 1.06f;
	const float hubH = labelH * 3.4f + gap * 3.f;
	const Rectf hubRect(center.x - hubW * 0.5f, center.y - hubH * 0.5f,
	                    center.x + hubW * 0.5f, center.y + hubH * 0.5f);
	EERIEDrawFill2DRectDegrad(hubRect.topLeft(), hubRect.bottomRight(), 0.0045f,
	                          Color(12, 15, 22, 222), Color(12, 15, 22, 222));
	drawLineRectangle(hubRect, 0.0035f, Color(208, 172, 96, 175));
	
	const float yLine1 = hubRect.top + gap * 1.4f;
	const float yLine2 = yLine1 + labelH + gap * 0.8f;
	const float yLine3 = yLine2 + labelH + gap * 0.6f;
	
	if(m_selectedIndex >= 0 && size_t(m_selectedIndex) < activeSlice.pageCount) {
		const SpellType st = known[activeSlice.pageStart + size_t(m_selectedIndex)];
		const SPELL_ICON & icon = spellicons[st];
		const float cost = ARX_SPELLS_GetManaCost(st, spellLvl);
		const bool canAfford = (player.manaPool.current >= cost);
		
		std::string_view spellLabel = getLocalised(icon.name);
		drawCenteredText(labelFont, center.x, yLine1,
		                 spellLabel, Color(255, 236, 184));
		
		char manaBuf[48];
		std::snprintf(manaBuf, sizeof(manaBuf), isRu ? "Мана: %.0f" : "Mana: %.0f", double(cost));
		drawCenteredText(labelFont, center.x, yLine2, manaBuf,
		                 canAfford ? Color(138, 228, 245) : Color(245, 108, 96));
	} else {
		drawCenteredText(labelFont, center.x, yLine1 + labelH * 0.35f,
		                 isRu ? "Колесо магии" : "Magic Wheel",
		                 Color(238, 214, 156));
	}
	
	if(activeSlice.totalPages > 1) {
		char pageBuf[32];
		std::snprintf(pageBuf, sizeof(pageBuf), isRu ? "Стр. %zu / %zu" : "Page %zu / %zu",
		              activeSlice.clampedPage + 1, activeSlice.totalPages);
		drawCenteredText(labelFont, center.x, yLine3, pageBuf,
		                 Color(196, 182, 148));
	}
	
	const bool gp = GInput->isGamepadActive();
	std::string_view hint;
	if(isRu) {
		hint = gp
			? "Отпустить LB: Каст  |  [X]: В прекаст  |  Крестовина: Стр."
			: "Отпустить: Каст  |  ПКМ: В прекаст  |  Колесо: Стр.";
	} else {
		hint = gp
			? "Release LB: Cast  |  [X]: Precast  |  D-Pad: Page"
			: "Release: Cast  |  RMB: Precast  |  Scroll: Page";
	}
	drawCenteredText(smallFont, center.x, backdropRect.bottom + 8.f * uiScale,
	                 hint, Color(224, 210, 178));
}
