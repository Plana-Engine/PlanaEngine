#pragma once

#include "plana/core/Log.h"

#define PLANA_GAME_LOG_DEBUG(Format, ...) PLANA_LOG_IN_CATEGORY(Debug, Game, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_GAME_LOG_INFO(Format, ...) PLANA_LOG_IN_CATEGORY(Info, Game, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_GAME_LOG_WARN(Format, ...) PLANA_LOG_IN_CATEGORY(Warn, Game, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_GAME_LOG_ERROR(Format, ...) PLANA_LOG_IN_CATEGORY(Error, Game, Format __VA_OPT__(, ) __VA_ARGS__)
