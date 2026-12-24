#pragma once

#include "Core/NpcifyModels.h"

#include <vector>

namespace Npcify
{
    /**
     * The time at which each Unicode code point of a speech block shows, in seconds from the start of
     * the block: the rule of the web (clients/web-client/src/character/staging-character-cues.ts). The
     * character times come first, then the word times; the times that are missing lie between them. A
     * pending block shows only what has a time (infinity for the others).
     */
    std::vector<double> BuildCharacterCues(const FStagingDialogueBlock& Block);
}
