#pragma once

#include "Core/NpcifyActorHost.h"
#include "Core/NpcifyActorWire.h"
#include "Core/NpcifyCharacterRuntime.h"

#include <cstdint>
#include <functional>
#include <string>

namespace Npcify
{
    /**
     * Plays the commands of an actor host session on a character runtime, as the Web SDK's
     * ActorPlayback does: the live stream of a turn, the durable staging (reconciled into the
     * stream that plays, never restarted), reactions, and the lifecycle (pause, resume,
     * interrupt, stop). It reports the staging that plays for the host's state.
     */
    class FNpcifyActorPlayback
    {
    public:
        /** A stream without its durable staging and without playback for this time has ended. */
        static constexpr int64_t StaleStreamMs = 60000;

        explicit FNpcifyActorPlayback(FNpcifyCharacterRuntime& InRuntime) : Runtime(InRuntime) {}

        /**
         * Loads the stored audio of a staging that plays as a whole (signed URLs), then calls
         * Ready with the staging. Without it the staging plays at once.
         */
        std::function<void(const FStagingResultPayload& Staging, std::function<void(const FStagingResultPayload&)> Ready)> LoadAudio;
        /** Live motion frames of the staging that plays (`motion_frames`). */
        std::function<void(const FNpcifyMsgPackValue& Event)> OnMotionFrames;
        /** A `reaction` command (not while paused). */
        std::function<void(const FNpcifyActorCommand& Command)> OnReaction;
        /** The playback changed: send the host's state. */
        std::function<void()> OnChanged;
        std::function<void(const std::string& Message)> OnError;

        void Apply(const FNpcifyActorCommand& Command, int64_t NowMs);
        /** Finds the end of playback. */
        void Tick(int64_t NowMs);
        /**
         * A new or lost session: the playback of the old session stops. Speech that the host
         * did not start (the opening of a new conversation) plays on.
         */
        void Reset();

        FNpcifyActorHostPlayback Report() const;
        const std::string& GetStagingId() const { return StagingId; }
        bool IsPaused() const { return bPaused; }

    private:
        struct FLive
        {
            bool bActive = false;
            std::string StagingId;
            std::string TaskId;
            uint64_t Sequence = 0;
        };

        void PlayWhole(const FStagingResultPayload& Staging, uint64_t Sequence);
        /** bAll: also speech that the host did not start (a lifecycle command of the server). */
        void Cancel(bool bAll = true);
        void Changed();

        FNpcifyCharacterRuntime& Runtime;
        FLive Live;
        std::string StagingId;
        bool bPaused = false;
        int Pending = 0;
        uint64_t Revision = 0;
        int64_t LastStreamAt = 0;
    };
}
