#pragma once

#include "smartp/toggles.h"

#include <cstddef>
#include <string>

namespace smartp {

// Atomic INI persistence for ToggleState (%LOCALAPPDATA%\SmartP\toggles.ini).
// Writes to a sibling temporary file, flushes buffers, and replaces atomically via MoveFileExW.
class ToggleStore {
public:
    static std::wstring DefaultPath();

    // Saves masterEnabled and every rule's enabled state by RuleMeta::id.
    static bool Save(const ToggleState& state,
                     const RuleMeta* metas,
                     size_t metaCount,
                     const std::wstring& path = DefaultPath(),
                     std::string* outError = nullptr);

    // Loads INI settings into `inOutState` (caller should pre-populate defaults).
    // If the file does not exist: sets *outFileFound = false, keeps defaults, and returns true.
    // Unknown rule keys are ignored gracefully for forward compatibility.
    static bool Load(ToggleState& inOutState,
                     const RuleMeta* metas,
                     size_t metaCount,
                     const std::wstring& path = DefaultPath(),
                     bool* outFileFound = nullptr,
                     std::string* outError = nullptr);
};

}  // namespace smartp
