#include "Core/NpcifyCharacterCues.h"

#include <algorithm>
#include <limits>
#include <string>

namespace Npcify
{
    namespace
    {
        constexpr double Unknown = -1.0;
        constexpr double Never = std::numeric_limits<double>::infinity();

        std::vector<std::string> SplitCodePoints(const std::string& Text)
        {
            std::vector<std::string> Out;
            for (size_t At = 0; At < Text.size();)
            {
                const unsigned char Lead = static_cast<unsigned char>(Text[At]);
                const size_t Length = Lead < 0x80 ? 1U : Lead < 0xE0 ? 2U : Lead < 0xF0 ? 3U : 4U;
                Out.push_back(Text.substr(At, Length));
                At += Length;
            }
            return Out;
        }

        bool IsSpace(const std::string& Character)
        {
            // Also the spaces of U+00A0 and U+3000, as String.trim of the web.
            return Character == " " || Character == "\t" || Character == "\n" || Character == "\r" ||
                Character == "\xC2\xA0" || Character == "\xE3\x80\x80";
        }

        /** Gives the characters of one cue, found after From, the times of the cue. */
        void ApplyCue(const std::vector<std::string>& Characters, const std::string& Text, double Start, double End,
            double Duration, size_t& From, std::vector<double>& Times)
        {
            const std::vector<std::string> Cue = SplitCodePoints(Text);
            if (Cue.empty())
            {
                return;
            }
            const auto Found = std::search(Characters.begin() + static_cast<std::ptrdiff_t>(From), Characters.end(), Cue.begin(), Cue.end());
            if (Found == Characters.end())
            {
                return;
            }
            const size_t First = static_cast<size_t>(Found - Characters.begin());
            Start = std::min(std::max(Start, 0.0), Duration);
            End = std::min(std::max(End, Start), Duration);
            for (size_t Offset = 0; Offset < Cue.size(); ++Offset)
            {
                double& Time = Times[First + Offset];
                if (Time == Unknown)
                {
                    Time = Start + (End - Start) * static_cast<double>(Offset) / static_cast<double>(Cue.size());
                }
            }
            From = First + Cue.size();
        }

        /** The characters without a time, between their neighbours. */
        void FillGaps(std::vector<double>& Times, double Duration, bool bComplete)
        {
            for (size_t Index = 0; Index < Times.size();)
            {
                if (Times[Index] != Unknown)
                {
                    ++Index;
                    continue;
                }
                const size_t Start = Index;
                while (Index < Times.size() && Times[Index] == Unknown)
                {
                    ++Index;
                }
                const bool bTail = Index == Times.size();
                const double Lower = Start == 0 ? 0.0 : Times[Start - 1];
                const double Upper = bTail ? Duration : Times[Index];
                const double Length = static_cast<double>(Index - Start);
                for (size_t At = Start; At < Index; ++At)
                {
                    const double Offset = static_cast<double>(At - Start);
                    const double Ratio = Start == 0 ? Offset / Length : (Offset + 1.0) / (Length + 1.0);
                    Times[At] = bTail && !bComplete ? Never : Lower + (Upper - Lower) * Ratio;
                }
            }
        }
    }

    std::vector<double> BuildCharacterCues(const FStagingDialogueBlock& Block)
    {
        std::vector<std::string> Characters = SplitCodePoints(Block.Text);
        const size_t Total = Characters.size();
        while (!Characters.empty() && IsSpace(Characters.back()))
        {
            Characters.pop_back();
        }
        const auto FirstLetter = std::find_if_not(Characters.begin(), Characters.end(), IsSpace);
        const size_t Leading = static_cast<size_t>(FirstLetter - Characters.begin());
        Characters.erase(Characters.begin(), FirstLetter);

        const double Duration = std::max(0.0, Block.EndTime - Block.StartTime);
        std::vector<double> Times(Characters.size(), Unknown);
        size_t From = 0;
        for (const FStagingCharacterCue& Cue : Block.Characters)
        {
            ApplyCue(Characters, Cue.Character, Cue.StartTime, Cue.EndTime, Duration, From, Times);
        }
        From = 0;
        for (const FStagingWordCue& Cue : Block.Words)
        {
            ApplyCue(Characters, Cue.Word, Cue.StartTime, Cue.EndTime, Duration, From, Times);
        }
        FillGaps(Times, Duration, !Block.bPending);
        for (size_t Index = 1; Index < Times.size(); ++Index)
        {
            Times[Index] = std::max(Times[Index], Times[Index - 1]);
        }
        // The spaces around the text show with the character beside them.
        Times.insert(Times.begin(), Leading, Times.empty() ? 0.0 : Times.front());
        Times.resize(Total, Times.empty() ? 0.0 : Times.back());
        return Times;
    }
}
