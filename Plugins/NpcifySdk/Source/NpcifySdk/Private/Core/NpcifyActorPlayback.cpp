#include "Core/NpcifyActorPlayback.h"

#include <exception>
#include <utility>

namespace Npcify
{
    void FNpcifyActorPlayback::Apply(const FNpcifyActorCommand& Command, int64_t NowMs)
    {
        switch (Command.Type)
        {
        case ENpcifyActorCommandType::Staging:
        {
            FStagingResultPayload Staging;
            try
            {
                Staging = FNpcifySchemaMapper::DecodeStaging(Command.Frame);
            }
            catch (const std::exception& Error)
            {
                if (OnError) OnError(std::string("An actor staging could not be read: ") + Error.what());
                return;
            }
            if (Live.bActive && Live.StagingId == Staging.StagingId)
            {
                // Reconcile the durable timeline into the running stream, no restart.
                const FLive Stream = Live;
                Live = FLive();
                uint64_t Sequence = 0;
                if (!Runtime.HandleTurnResult(Stream.TaskId, Staging, &Sequence))
                {
                    PlayWhole(Staging, Sequence != 0 ? Sequence : Stream.Sequence);
                }
            }
            else
            {
                Live = FLive();
                const uint64_t Sequence = Runtime.BeginTurnRequest();
                Runtime.SetActiveStagingId(Staging.StagingId);
                PlayWhole(Staging, Sequence);
            }
            // Tick clears it when the reply has already ended.
            StagingId = Staging.StagingId;
            break;
        }
        case ENpcifyActorCommandType::Stream:
        {
            const std::string Type = Command.StreamEventType();
            if (Type == "start")
            {
                // A start cancels any earlier playback.
                ++Revision;
                Pending = 0;
                if (Runtime.IsPlaybackActive()) Runtime.StopSpeaking();
                const FNpcifyMsgPackValue* Task = Command.Event.FindField("taskId");
                Live.bActive = true;
                Live.StagingId = Command.StagingId;
                Live.TaskId = Task && Task->IsString() ? Task->StringValue : Command.StagingId;
                Live.Sequence = Runtime.BeginTurnRequest();
                Runtime.BeginStreamTurn(Live.TaskId, Live.Sequence);
                Runtime.HandleStreamEvent(Command.Event);
                StagingId = Command.StagingId;
                LastStreamAt = NowMs;
                break;
            }
            if (Type == "motion_frames")
            {
                // Live motion frames can arrive after the durable staging command.
                if ((Live.bActive && Command.StagingId == Live.StagingId) || (!StagingId.empty() && Command.StagingId == StagingId))
                {
                    if (OnMotionFrames) OnMotionFrames(Command.Event);
                }
                return;
            }
            if (!Live.bActive || Command.StagingId != Live.StagingId)
            {
                return;
            }
            LastStreamAt = NowMs;
            Runtime.HandleStreamEvent(Command.Event);
            if (Type == "error")
            {
                // The server reports TURN_FAILED. The next turn needs an idle host.
                ++Revision;
                Runtime.HandleTurnFailure(Live.TaskId);
                Runtime.EndTurnRequest(Live.Sequence);
                Live = FLive();
                StagingId.clear();
            }
            if (Type == "speech_chunk" || Type == "speech_complete")
            {
                // Audio data changes no host state.
                return;
            }
            break;
        }
        case ENpcifyActorCommandType::Reaction:
            if (!bPaused && OnReaction) OnReaction(Command);
            break;
        case ENpcifyActorCommandType::Lifecycle:
            if (Command.Action == "pause")
            {
                if (Live.bActive)
                {
                    // Pause cancels generation, so this stream can never complete.
                    Cancel();
                }
                bPaused = true;
                Runtime.PausePlayback();
            }
            else if (Command.Action == "resume")
            {
                bPaused = false;
                Runtime.ResumePlayback();
            }
            else
            {
                Cancel();
            }
            break;
        default:
            return;
        }
        Changed();
    }

    void FNpcifyActorPlayback::Tick(int64_t NowMs)
    {
        if (StagingId.empty() || Pending > 0 || Runtime.IsPlaybackActive())
        {
            return;
        }
        if (Live.bActive && NowMs - LastStreamAt < StaleStreamMs)
        {
            // The reply played; its durable staging is still to come.
            return;
        }
        Live = FLive();
        StagingId.clear();
        Changed();
    }

    void FNpcifyActorPlayback::Reset()
    {
        Cancel(false);
        Changed();
    }

    FNpcifyActorHostPlayback FNpcifyActorPlayback::Report() const
    {
        FNpcifyActorHostPlayback Out;
        Out.StagingId = StagingId;
        Out.CognitiveLoad = StagingId.empty() && Pending == 0 ? 0.0 : 1.0;
        return Out;
    }

    void FNpcifyActorPlayback::PlayWhole(const FStagingResultPayload& Staging, uint64_t Sequence)
    {
        const uint64_t Expected = Revision;
        if (!LoadAudio)
        {
            Runtime.PlayTurnStaging(Staging, Sequence);
            return;
        }
        ++Pending;
        LoadAudio(Staging, [this, Expected, Sequence](const FStagingResultPayload& Loaded) {
            if (Expected != Revision)
            {
                // A cancel or a newer turn came while the audio loaded.
                return;
            }
            --Pending;
            Runtime.PlayTurnStaging(Loaded, Sequence);
            Changed();
        });
    }

    void FNpcifyActorPlayback::Cancel(bool bAll)
    {
        ++Revision;
        const bool bOwned = Live.bActive || !StagingId.empty() || Pending > 0;
        if ((bAll || bOwned) && (Runtime.IsPlaybackActive() || Runtime.IsThinking())) Runtime.StopSpeaking();
        Live = FLive();
        StagingId.clear();
        Pending = 0;
        bPaused = false;
        Runtime.ResumePlayback();
    }

    void FNpcifyActorPlayback::Changed()
    {
        if (OnChanged) OnChanged();
    }
}
