#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace Npcify
{
    /** The decoded part of a voice that still arrives (docs/streaming_reply.md, "Engine SDKs"). */
    struct FNpcifyLiveVoice
    {
        /** Interleaved samples. The engine plays them in order, and keeps its own position. */
        std::vector<int16_t> Samples;
        int SampleRate = 0;
        int Channels = 0;
        /** The frames that the engine can play now: the clock of the reply waits at the same place. */
        size_t PlayableFrames = 0;
        /** All audio is here: the voice ends after PlayableFrames. */
        bool bEnded = false;

        size_t GetFrames() const { return Channels > 0 ? Samples.size() / static_cast<size_t>(Channels) : 0; }
        double ToSeconds(size_t Frames) const { return SampleRate > 0 ? static_cast<double>(Frames) / SampleRate : 0.0; }
    };

    /** Decodes a voice part by part. The engine makes one for each stream. */
    class INpcifyVoiceDecoder
    {
    public:
        virtual ~INpcifyVoiceDecoder() = default;
        /** Appends the samples of the complete audio frames so far to Out. */
        virtual void Append(const uint8_t* Data, size_t Length, FNpcifyLiveVoice& Out) = 0;
        /** No more data comes: decodes the rest. */
        virtual void End(FNpcifyLiveVoice& Out) = 0;
    };
}
