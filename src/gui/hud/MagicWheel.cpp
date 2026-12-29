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
#include "graphics/Vertex.h"
#include "graphics/data/TextureContainer.h"
#include "graphics/font/Font.h"
#include "graphics/font/FontCache.h"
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

TexturedVertex make2DVert(const Vec2f & p, float z, Color col) noexcept {
	TexturedVertex v;
	v.p = Vec3f(p.x, p.y, z);
	v.w = 1.f;
	v.color = col.toRGBA();
	v.uv = Vec2f(0.f);
	return v;
}

void drawFilledRadialDisc(const Vec2f & center, float radius, int segments,
                          float z, Color centerCol, Color edgeCol) {
	std::vector<TexturedVertex> verts;
	verts.reserve(size_t(segments) * 3);
	const TexturedVertex cVert = make2DVert(center, z, centerCol);
	for(int i = 0; i < segments; i++) {
		const float a0 = (glm::two_pi<float>() * float(i)) / float(segments);
		const float a1 = (glm::two_pi<float>() * float(i + 1)) / float(segments);
		const Vec2f p0(center.x + std::sin(a0) * radius, center.y - std::cos(a0) * radius);
		const Vec2f p1(center.x + std::sin(a1) * radius, center.y - std::cos(a1) * radius);
		verts.push_back(cVert);
		verts.push_back(make2DVert(p0, z, edgeCol));
		verts.push_back(make2DVert(p1, z, edgeCol));
	}
	GRenderer->ResetTexture(0);
	EERIEDRAWPRIM(Renderer::TriangleList, verts.data(), verts.size());
}

void drawAnnularSector(const Vec2f & center, float innerR, float outerR,
                       float startAngle, float endAngle, int steps,
                       float z, Color innerCol, Color outerCol) {
	if(steps < 1 || outerR <= innerR) {
		return;
	}
	std::vector<TexturedVertex> verts;
	verts.reserve(size_t(steps) * 6);
	for(int i = 0; i < steps; i++) {
		const float t0 = float(i) / float(steps);
		const float t1 = float(i + 1) / float(steps);
		const float a0 = startAngle + (endAngle - startAngle) * t0;
		const float a1 = startAngle + (endAngle - startAngle) * t1;
		const Vec2f d0(std::sin(a0), -std::cos(a0));
		const Vec2f d1(std::sin(a1), -std::cos(a1));
		
		const TexturedVertex vIn0 = make2DVert(center + d0 * innerR, z, innerCol);
		const TexturedVertex vOut0 = make2DVert(center + d0 * outerR, z, outerCol);
		const TexturedVertex vIn1 = make2DVert(center + d1 * innerR, z, innerCol);
		const TexturedVertex vOut1 = make2DVert(center + d1 * outerR, z, outerCol);
		
		verts.push_back(vIn0);
		verts.push_back(vOut0);
		verts.push_back(vOut1);
		
		verts.push_back(vIn0);
		verts.push_back(vOut1);
		verts.push_back(vIn1);
	}
	GRenderer->ResetTexture(0);
	EERIEDRAWPRIM(Renderer::TriangleList, verts.data(), verts.size());
}

void drawDiamondPip(const Vec2f & pos, float halfSize, float z, Color fillCol) {
	TexturedVertex v[6];
	const Vec2f top(pos.x, pos.y - halfSize);
	const Vec2f right(pos.x + halfSize, pos.y);
	const Vec2f bottom(pos.x, pos.y + halfSize);
	const Vec2f left(pos.x - halfSize, pos.y);
	v[0] = make2DVert(top, z, fillCol);
	v[1] = make2DVert(right, z, fillCol);
	v[2] = make2DVert(bottom, z, fillCol);
	v[3] = make2DVert(top, z, fillCol);
	v[4] = make2DVert(bottom, z, fillCol);
	v[5] = make2DVert(left, z, fillCol);
	GRenderer->ResetTexture(0);
	EERIEDRAWPRIM(Renderer::TriangleList, v, 6);
}

void drawCenteredText(Font * font, float centerX, float y, std::string_view text, Color color) {
	if(!font || text.empty()) {
		return;
	}
	const Font::TextSize ts = font->getTextSize(text);
	const int tx = int(std::round(centerX - float(ts.width()) * 0.5f)) - ts.start();
	const int ty = int(std::round(y));
	font->draw(tx + 2, ty + 2, text, Color(8, 5, 3, std::min<u8>(color.a, 225)));
	font->draw(tx, ty, text, color);
}

// Splits a spell title cleanly across at most 2 centered lines if wider than maxWidth
void drawWrappedCenteredTitle(Font * font, float centerX, float topY, float maxWidth,
                              std::string_view text, Color color, float & outBottomY) {
	if(!font || text.empty()) {
		outBottomY = topY;
		return;
	}
	const float lineH = float(font->getLineHeight());
	if(float(font->getTextSize(text).width()) <= maxWidth) {
		drawCenteredText(font, centerX, topY, text, color);
		outBottomY = topY + lineH;
		return;
	}
	// Find space closest to midpoint for balanced 2-line medieval title
	const size_t mid = text.size() / 2;
	size_t bestSpace = std::string_view::npos;
	size_t bestDist = text.size();
	for(size_t i = 1; i + 1 < text.size(); i++) {
		if(text[i] == ' ') {
			const size_t dist = (i > mid) ? (i - mid) : (mid - i);
			if(dist < bestDist) {
				bestDist = dist;
				bestSpace = i;
			}
		}
	}
	if(bestSpace != std::string_view::npos) {
		drawCenteredText(font, centerX, topY, text.substr(0, bestSpace), color);
		drawCenteredText(font, centerX, topY + lineH * 0.92f, text.substr(bestSpace + 1), color);
		outBottomY = topY + lineH * 1.92f;
	} else {
		drawCenteredText(font, centerX, topY, text, color);
		outBottomY = topY + lineH;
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

MagicWheelGui::~MagicWheelGui() {
	releaseFonts();
}

void MagicWheelGui::releaseFonts() {
	if(m_titleFont) {
		FontCache::releaseFont(m_titleFont);
		m_titleFont = nullptr;
	}
	if(m_subFont) {
		FontCache::releaseFont(m_subFont);
		m_subFont = nullptr;
	}
	m_cachedTitleSize = 0;
	m_cachedSubSize = 0;
}

void MagicWheelGui::ensureFonts(float uiScale) {
	Font * base = hFontControls ? hFontControls : (hFontInBook ? hFontInBook : hFontInGame);
	if(!base) {
		return;
	}
	const unsigned wantTitle = std::max(20u, unsigned(std::lround(27.f * uiScale)));
	const unsigned wantSub = std::max(15u, unsigned(std::lround(19.f * uiScale)));
	if(m_titleFont && m_subFont && m_cachedTitleSize == wantTitle && m_cachedSubSize == wantSub) {
		return;
	}
	releaseFonts();
	m_titleFont = FontCache::getFont(base->getName(), wantTitle, base->getWeight());
	m_subFont = FontCache::getFont(base->getName(), wantSub, base->getWeight());
	m_cachedTitleSize = wantTitle;
	m_cachedSubSize = wantSub;
}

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
	ensureFonts(uiScale);
	
	const float innerR = 114.f * uiScale;
	const float outerR = 232.f * uiScale;
	const float iconRingR = (innerR + outerR) * 0.50f;
	const float iconSize = 54.f * uiScale;
	
	// Aim vector: gamepad stick if active, else mouse offset
	if(GInput->isGamepadWheelHeld()) {
		const Vec2f gpAxis = GInput->getGamepadWheelAxis();
		const int slice = gamepad_math::computeRadialWheelSlice(gpAxis, activeSlice.pageCount, 0.28f);
		if(slice >= 0) {
			m_selectedIndex = slice;
		}
	} else if(!g_forceMagicWheel) {
		if(PLAYER_MOUSELOOK_ON || (player.Interface & INTER_COMBATMODE)) {
			m_mouseAimOffset += GInput->getRelativeMouseMovement() * 1.15f;
			const float maxOff = outerR * 1.05f;
			const float len = glm::length(m_mouseAimOffset);
			if(len > maxOff && len > 1e-4f) {
				m_mouseAimOffset *= (maxOff / len);
			}
		} else {
			m_mouseAimOffset = Vec2f(DANAEMouse) - center;
		}
		m_selectedIndex = gamepad_math::computeRadialWheelSlice(
			m_mouseAimOffset, activeSlice.pageCount, innerR * 0.45f);
	}
	
	// Right-click or Gamepad X binds hovered spell directly into Precast [1][2][3]
	const bool precastPressed = GInput->consumeGamepadWheelPrecastPress() || eeMouseDown2();
	if(precastPressed && m_selectedIndex >= 0 && size_t(m_selectedIndex) < activeSlice.pageCount) {
		precastWheelSpell(known[activeSlice.pageStart + size_t(m_selectedIndex)]);
	}
	
	// Render authentic Arx Fatalis circular forged-bronze & smoked-obsidian Arcane Astrolabe
	UseRenderState blendState(render2D().blend(BlendSrcAlpha, BlendInvSrcAlpha));
	
	// 1. Soft circular dungeon shadow vignette (zero rectangular edges)
	drawFilledRadialDisc(center, outerR + 62.f * uiScale, 64, 0.0065f,
	                     Color(10, 7, 4, 175), Color(10, 7, 4, 0));
	
	// 2. Dark engraved base ring behind all wedges
	drawAnnularSector(center, innerR - 4.f * uiScale, outerR + 8.f * uiScale,
	                  0.f, glm::two_pi<float>(), 64, 0.0060f,
	                  Color(18, 12, 8, 228), Color(12, 8, 5, 215));
	
	const float spellLvl = player.spellLevel();
	Font * titleFont = m_titleFont ? m_titleFont : (hFontControls ? hFontControls : hFontInGame);
	Font * subFont = m_subFont ? m_subFont : (hFontInBook ? hFontInBook : hFontDebug);
	const bool isRu = (config.interface.language.compare(0, 2, "ru") == 0);
	
	// 3. Curved radial bronze/amber spell sectors
	if(activeSlice.pageCount > 0) {
		const float sectorAngle = glm::two_pi<float>() / float(activeSlice.pageCount);
		const float seamGap = (activeSlice.pageCount > 1) ? 0.032f : 0.f;
		
		for(size_t i = 0; i < activeSlice.pageCount; i++) {
			const SpellType st = known[activeSlice.pageStart + i];
			const SPELL_ICON & icon = spellicons[st];
			const bool selected = (int(i) == m_selectedIndex);
			const float cost = ARX_SPELLS_GetManaCost(st, spellLvl);
			const bool canAfford = (player.manaPool.current >= cost);
			
			const float midAngle = sectorAngle * float(i);
			const float a0 = midAngle - sectorAngle * 0.5f + seamGap;
			const float a1 = midAngle + sectorAngle * 0.5f - seamGap;
			const float wInner = innerR + 4.f * uiScale;
			const float wOuter = selected ? (outerR + 3.f * uiScale) : (outerR - 3.f * uiScale);
			
			Color colIn, colOut, rimCol;
			if(selected) {
				if(canAfford) {
					colIn = Color(78, 49, 18, 232);
					colOut = Color(168, 114, 42, 238);
					rimCol = Color(248, 206, 116, 250);
				} else {
					colIn = Color(72, 20, 16, 232);
					colOut = Color(138, 38, 30, 236);
					rimCol = Color(235, 96, 82, 245);
				}
			} else {
				colIn = Color(32, 23, 15, 205);
				colOut = Color(22, 16, 11, 218);
				rimCol = canAfford ? Color(136, 102, 56, 160) : Color(110, 48, 42, 145);
			}
			
			drawAnnularSector(center, wInner, wOuter, a0, a1, 14, 0.0055f, colIn, colOut);
			
			// Forged bronze-gold outer arc highlight on each wedge
			const float rimThick = (selected ? 4.5f : 2.f) * uiScale;
			drawAnnularSector(center, wOuter - rimThick, wOuter, a0, a1, 14, 0.0048f, rimCol, rimCol);
			
			// Subtle circular warm glow halo behind the selected spell glyph
			const Vec2f slotCenter = gamepad_math::computeRadialSlotPosition(
				center, iconRingR, i, activeSlice.pageCount);
			if(selected) {
				drawFilledRadialDisc(slotCenter, iconSize * 0.74f, 24, 0.0049f,
				                     canAfford ? Color(255, 210, 112, 92) : Color(235, 84, 72, 82),
				                     Color(255, 195, 90, 0));
				// Small golden chevron pip pointing from inner hub toward active sector
				const Vec2f pipPos = gamepad_math::computeRadialSlotPosition(
					center, innerR + 1.5f * uiScale, i, activeSlice.pageCount);
				drawDiamondPip(pipPos, 6.f * uiScale, 0.0038f, rimCol);
			}
			
			if(icon.tc) {
				const float half = (selected ? iconSize * 0.56f : iconSize * 0.48f);
				const Rectf iconRect(slotCenter.x - half, slotCenter.y - half,
				                     slotCenter.x + half, slotCenter.y + half);
				const Color iconTint = canAfford
					? (selected ? Color(255, 246, 214) : Color(218, 202, 168))
					: Color(192, 90, 82);
				EERIEDrawBitmap(iconRect, 0.0042f, icon.tc, iconTint);
			}
		}
		
		// Engraved bronze divider pips along the outer seal rim
		for(size_t i = 0; i < activeSlice.pageCount; i++) {
			const float sepAngle = sectorAngle * (float(i) + 0.5f);
			const Vec2f d(std::sin(sepAngle), -std::cos(sepAngle));
			drawDiamondPip(center + d * (outerR + 4.f * uiScale), 3.2f * uiScale, 0.0040f,
			               Color(196, 152, 86, 205));
		}
	}
	
	// 4. Engraved outer & inner forged bronze astrolabe rings
	drawAnnularSector(center, outerR + 3.f * uiScale, outerR + 6.5f * uiScale,
	                  0.f, glm::two_pi<float>(), 64, 0.0045f,
	                  Color(148, 112, 62, 225), Color(204, 162, 94, 235));
	drawAnnularSector(center, outerR + 6.5f * uiScale, outerR + 8.5f * uiScale,
	                  0.f, glm::two_pi<float>(), 64, 0.0045f,
	                  Color(54, 38, 20, 220), Color(24, 16, 9, 180));
	
	// 5. Central circular obsidian-and-bronze Arcane Seal
	drawFilledRadialDisc(center, innerR, 48, 0.0046f,
	                     Color(34, 24, 16, 242), Color(16, 11, 7, 248));
	drawAnnularSector(center, innerR - 4.f * uiScale, innerR + 1.f * uiScale,
	                  0.f, glm::two_pi<float>(), 48, 0.0040f,
	                  Color(198, 156, 86, 235), Color(132, 96, 48, 225));
	drawAnnularSector(center, innerR - 10.f * uiScale, innerR - 8.5f * uiScale,
	                  0.f, glm::two_pi<float>(), 48, 0.0040f,
	                  Color(148, 112, 58, 145), Color(148, 112, 58, 145));
	
	// 6. Authentic Arx Fatalis serif typography centered inside the circular seal
	const float subH = subFont ? float(subFont->getLineHeight()) : (18.f * uiScale);
	const float titleMaxW = innerR * 1.66f;
	
	if(activeSlice.pageCount == 0) {
		float dummyY = 0.f;
		drawWrappedCenteredTitle(titleFont, center.x, center.y - subH * 0.9f, titleMaxW,
		                         isRu ? "Нет заклинаний" : "No known spells",
		                         Color(232, 208, 162), dummyY);
	} else if(m_selectedIndex >= 0 && size_t(m_selectedIndex) < activeSlice.pageCount) {
		const SpellType st = known[activeSlice.pageStart + size_t(m_selectedIndex)];
		const SPELL_ICON & icon = spellicons[st];
		const float cost = ARX_SPELLS_GetManaCost(st, spellLvl);
		const bool canAfford = (player.manaPool.current >= cost);
		
		std::string_view spellLabel = getLocalised(icon.name);
		const bool twoLines = titleFont && float(titleFont->getTextSize(spellLabel).width()) > titleMaxW;
		const float titleH = titleFont ? float(titleFont->getLineHeight()) : (24.f * uiScale);
		const float blockH = titleH * (twoLines ? 1.92f : 1.0f)
			+ subH * (activeSlice.totalPages > 1 ? 2.15f : 1.15f);
		
		float curY = center.y - blockH * 0.5f;
		drawWrappedCenteredTitle(titleFont, center.x, curY, titleMaxW,
		                         spellLabel, Color(252, 232, 184), curY);
		
		char manaBuf[48];
		std::snprintf(manaBuf, sizeof(manaBuf), isRu ? "Мана: %.0f" : "Mana: %.0f", double(cost));
		drawCenteredText(subFont, center.x, curY + 3.f * uiScale, manaBuf,
		                 canAfford ? Color(142, 218, 240) : Color(238, 102, 88));
		
		if(activeSlice.totalPages > 1) {
			char pageBuf[32];
			std::snprintf(pageBuf, sizeof(pageBuf), isRu ? "Круг %zu / %zu" : "Circle %zu / %zu",
			              activeSlice.clampedPage + 1, activeSlice.totalPages);
			drawCenteredText(subFont, center.x, curY + subH + 5.f * uiScale, pageBuf,
			                 Color(196, 172, 128));
		}
	} else {
		float curY = center.y - subH * 1.1f;
		drawWrappedCenteredTitle(titleFont, center.x, curY, titleMaxW,
		                         isRu ? "Круг магии" : "Arcane Wheel",
		                         Color(238, 210, 152), curY);
		if(activeSlice.totalPages > 1) {
			char pageBuf[32];
			std::snprintf(pageBuf, sizeof(pageBuf), isRu ? "Круг %zu / %zu" : "Circle %zu / %zu",
			              activeSlice.clampedPage + 1, activeSlice.totalPages);
			drawCenteredText(subFont, center.x, curY + 4.f * uiScale, pageBuf,
			                 Color(196, 172, 128));
		}
	}
	
	// 7. Crisp medieval serif hint gently floating beneath the bronze astrolabe
	const bool gp = GInput->isGamepadActive();
	std::string_view hint;
	if(isRu) {
		hint = gp
			? "Отпустить LB - Сотворить  /  [X] - В прекаст  /  Крестовина - Круг"
			: "Отпустить - Сотворить  /  ПКМ - В прекаст  /  Колесо мыши - Круг";
	} else {
		hint = gp
			? "Release LB - Cast  /  [X] - Precast  /  D-Pad - Circle"
			: "Release - Cast  /  RMB - Precast  /  Scroll - Circle";
	}
	drawCenteredText(subFont, center.x, center.y + outerR + 22.f * uiScale,
	                 hint, Color(230, 210, 168));
}
