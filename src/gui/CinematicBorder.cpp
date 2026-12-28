/*
 * Copyright 2014-2022 Arx Libertatis Team (see the AUTHORS file)
 *
 * This file is part of Arx Libertatis.
 *
 * Arx Libertatis is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Arx Libertatis is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Arx Libertatis.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "gui/CinematicBorder.h"

#include "core/Core.h"
#include "core/GameTime.h"
#include "game/Player.h"
#include "graphics/Renderer.h"
#include "gui/Interface.h"
#include "util/Cast.h"


CinematicBorder cinematicBorder = CinematicBorder();

CinematicBorder::CinematicBorder()
	: CINEMA_DECAL(0)
	, m_active(false)
	, m_direction(0)
	, m_startTime(0)
{}

bool CinematicBorder::isActive() const {
	return m_active;
}

GameDuration CinematicBorder::elapsedTime() const {
	return g_gameTime.now() - m_startTime;
}

void CinematicBorder::reset() {
	m_active = false;
	m_direction = 0;
}

void CinematicBorder::set(bool status, bool smooth) {
	
	if(status) {
		m_active = true;
		m_startTime = g_gameTime.now();
	} else {
		m_active = false;
		m_startTime = 0;
	}
	
	if(m_active) {
		if(smooth) {
			m_direction = 1;
		} else {
			CINEMA_DECAL = 100;
		}
	} else {
		if(smooth) {
			m_direction = -1;
		} else {
			CINEMA_DECAL = 0;
		}
	}
	
	if(player.Interface & INTER_INVENTORY) {
		player.Interface &= ~INTER_INVENTORY;
	}
	
	if(player.Interface & INTER_INVENTORYALL) {
		player.Interface &= ~INTER_INVENTORYALL;
	}
	
}

void CinematicBorder::update() {
	
	if(m_direction == 1) {
		CINEMA_DECAL += g_platformTime.lastFrameDuration() / 10ms;

		if(CINEMA_DECAL > 100.f) {
			CINEMA_DECAL = 100.f;
			m_direction = 0;
		}
	} else if(m_direction == -1) {
		CINEMA_DECAL -= g_platformTime.lastFrameDuration() / 10ms;

		if(CINEMA_DECAL < 0.f) {
			CINEMA_DECAL = 0.f;
			m_direction = 0;
		}
	}
}

void CinematicBorder::render() const {
	// Arx Reborn: render in-engine 3D cutscenes full-screen without black letterbox bars,
	// while keeping m_active and CINEMA_DECAL intact for scripts, controls, and subtitles.
}
