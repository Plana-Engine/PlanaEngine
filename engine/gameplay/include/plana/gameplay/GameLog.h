#pragma once

// Logging for game code (games/*). Lines go to the Game log category, so `log_read` with category "Game" shows only
// game lines; a line logged inside a game system also names that system ("<project_name>.<system>") and its tick.
// Game code logs only through these macros (cmake/CheckArchitecture.cmake refuses plana/core/Log.h in games/*).
// Usage: PLANA_GAME_LOG_INFO("coin picked up, {} left", CoinsLeft);

#include "plana/core/Log.h"

#define PLANA_GAME_LOG_TRACE(Format, ...) PLANA_LOG_TRACE(Game, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_GAME_LOG_DEBUG(Format, ...) PLANA_LOG_DEBUG(Game, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_GAME_LOG_INFO(Format, ...) PLANA_LOG_INFO(Game, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_GAME_LOG_WARN(Format, ...) PLANA_LOG_WARN(Game, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_GAME_LOG_ERROR(Format, ...) PLANA_LOG_ERROR(Game, Format __VA_OPT__(, ) __VA_ARGS__)
