#pragma once

#include "CoreTypes.h"

namespace hpp {

class SettingsStore {
public:
    static GameSettings Sanitize(const GameSettings& raw);
    static bool Load(const char* internalDataDir, GameSettings& outSettings);
    static bool Save(const char* internalDataDir, const GameSettings& settings);
};

} // namespace hpp
