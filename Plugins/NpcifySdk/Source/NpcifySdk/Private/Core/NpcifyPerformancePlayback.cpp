#include "Core/NpcifyPerformancePlayback.h"

#include "Core/NpcifyCharacterCues.h"

#include <algorithm>
#include <atomic>
#include <iterator>

namespace Npcify
{
    namespace
    {
        std::atomic<int64_t> PerformanceCounter{0};
    }

    FNpcifyPerformancePlayback::FNpcifyPerformancePlayback(FNpcifyCharacterRuntime& InRuntime) : Runtime(InRuntime)
    {
        Runtime.OnAudioBlock = [this, Next = Runtime.OnAudioBlock](const FStagingDialogueBlock& Block, const FNpcifyDecodedAudio& Audio)
        {
            const auto Stream = Streams.find(FStreamKey(TaskId, Block.Audio.StreamId));
            if (bActive && Stream != Streams.end())
            {
                Stream->second.bStarted = true;
            }
            if (Next) Next(Block, Audio);
        };
        Runtime.OnSpeechEnd = [this, Next = Runtime.OnSpeechEnd](const FStagingResultPayload& Staging)
        {
            if (bActive)
            {
                EndBlock();
                Position = std::max(Position, Staging.Timeline.Duration);
                bActive = false;
                Push(ENpcifyPerformanceEvent::Finished);
            }
            if (Next) Next(Staging);
        };
        Runtime.OnToolCall = [this, Next = Runtime.OnToolCall](const FNpcifyStagingToolCall& Call)
        {
            if (bActive) Push(ENpcifyPerformanceEvent::ToolCall, Call.Id);
            if (Next) Next(Call);
        };
    }

    int64_t FNpcifyPerformancePlayback::Play(const FNpcifyPerformancePart& Timeline, bool bComplete, bool bInSilent)
    {
        Stop(false);
        Runtime.StopSpeaking();
        Runtime.ResumePlayback();
        Id = ++PerformanceCounter;
        RuntimeTask = "performance-" + std::to_string(Id);
        TaskId = Timeline.TaskId;
        StagingId = Timeline.StagingId;
        Revision = 0;
        LostBlocks.clear();
        bDecodeFailed = false;
        bSilent = bInSilent;
        bActive = true;
        Position = 0.0;
        // The audio of another reply that did not play goes.
        for (auto At = Streams.begin(); At != Streams.end();)
        {
            At = At->first.first != TaskId ? Streams.erase(At) : std::next(At);
        }
        Runtime.GetStagingPlayer().ClearLiveAudio();
        Push(ENpcifyPerformanceEvent::Started);
        Runtime.BeginStreamTurn(RuntimeTask);
        for (auto& Item : Streams)
        {
            Item.second.bReady = Item.second.bStarted = Item.second.bStalled = false;
            for (const FNpcifyPerformancePart& Chunk : Item.second.Chunks)
            {
                Forward(Item.first, Chunk);
            }
            Feed(Item.first, Item.second);
            ForwardEnd(Item.first, Item.second);
        }
        Apply(Timeline, bComplete);
        return Id;
    }

    void FNpcifyPerformancePlayback::Update(const FNpcifyPerformancePart& Timeline, bool bComplete)
    {
        if (bActive)
        {
            Apply(Timeline, bComplete);
        }
    }

    void FNpcifyPerformancePlayback::Apply(const FNpcifyPerformancePart& Part, bool bComplete)
    {
        Latest = Part;
        bReplyComplete = bComplete;
        bCuesOld = true;
        FStagingResultPayload Result;
        Result.TaskId = RuntimeTask;
        Result.StagingId = StagingId;
        Result.Timeline = FNpcifySchemaMapper::MapTimeline(*Part.Value);
        const FStagingTimeline& Timeline = Result.Timeline;
        FirstAnimation = -1.0;
        for (const FStagingAnimationClip& Clip : Timeline.Animations)
        {
            FirstAnimation = FirstAnimation < 0.0 ? Clip.StartTime : std::min(FirstAnimation, Clip.StartTime);
        }
        if (bComplete)
        {
            Runtime.LoadStoredMotion(StagingId, Timeline.Motion);
        }
        if (bComplete && Timeline.Dialogue.empty() && !Runtime.GetStagingPlayer().IsPlaying())
        {
            // A streamed reply starts with its first block: a reply of only motion plays as a whole.
            Runtime.CancelStreamTurn(RuntimeTask);
            Runtime.PlayStaging(Result);
            return;
        }
        if (!bComplete || Revision == 0)
        {
            Runtime.HandleStreamEvent(FNpcifyMsgPackValue::MakeMap({
                {"type", FNpcifyMsgPackValue::MakeString("staging_live")},
                {"taskId", FNpcifyMsgPackValue::MakeString(RuntimeTask)},
                {"stagingId", FNpcifyMsgPackValue::MakeString(StagingId)},
                {"revision", FNpcifyMsgPackValue::MakeInt(++Revision)},
                {"timeline", *Part.Value},
            }));
        }
        if (bComplete && bActive && Runtime.IsPlaybackActive())
        {
            Runtime.HandleTurnResult(RuntimeTask, Result);
        }
        if (bActive && !Runtime.IsPlaybackActive())
        {
            Fail("INVALID", FNpcifyStreamTurn::ChangedDialogueMessage);
        }
    }

    void FNpcifyPerformancePlayback::AppendAudio(const std::string& InTaskId, const std::string& StreamId, const FNpcifyPerformancePart& Chunk)
    {
        if (StreamId.empty() || !Chunk.Value)
        {
            return;
        }
        const FStreamKey Key(InTaskId, StreamId);
        FStream& Stream = Streams[Key];
        if (Stream.bComplete || Stream.bBroken)
        {
            return;
        }
        const FNpcifyMsgPackValue* Index = Chunk.Value->FindField("chunkIndex");
        if (!Index || Index->AsInt64(-1) != static_cast<int64_t>(Stream.Chunks.size()))
        {
            Stream.Message = "A part of the speech audio is missing.";
            BreakStream(Key);
            return;
        }
        Stream.Chunks.push_back(Chunk);
        Decode(Stream, Chunk);
        Forward(Key, Chunk);
        Feed(Key, Stream);
    }

    void FNpcifyPerformancePlayback::CompleteAudio(const std::string& InTaskId, const std::string& StreamId)
    {
        const FStreamKey Key(InTaskId, StreamId);
        FStream& Stream = Streams[Key];
        if (Stream.bComplete || Stream.bBroken)
        {
            return;
        }
        if (Stream.Chunks.empty())
        {
            Stream.Message = "The speech audio is empty.";
            BreakStream(Key);
            return;
        }
        Stream.bComplete = true;
        if (Stream.Voice)
        {
            Stream.Decoder->End(*Stream.Voice);
            Stream.Voice->bEnded = true;
            if (Stream.Voice->Samples.empty())
            {
                // Not a voice that this decoder reads: the engine tries the whole audio.
                Stream.Voice.reset();
            }
        }
        Feed(Key, Stream);
        ForwardEnd(Key, Stream);
    }

    void FNpcifyPerformancePlayback::FailAudio(const std::string& InTaskId, const std::string& StreamId, const std::string& Message)
    {
        const FStreamKey Key(InTaskId, StreamId);
        FStream& Stream = Streams[Key];
        if (Stream.bComplete || Stream.bFailed)
        {
            return;
        }
        Stream.bFailed = true;
        Stream.Message = Message;
        BreakStream(Key);
    }

    void FNpcifyPerformancePlayback::BreakStream(const FStreamKey& Key)
    {
        FStream& Stream = Streams[Key];
        const bool bWasReady = Stream.bReady;
        Stream.bBroken = true;
        Stream.Chunks.clear();
        ForwardEnd(Key, Stream);
        if (Stream.bStarted && bActive && Key.first == TaskId)
        {
            // The voice that came plays; then the reply fails.
            return;
        }
        Stream.Voice.reset();
        Stream.bReady = false;
        if (bWasReady && bActive && Key.first == TaskId)
        {
            Runtime.DropLiveAudio(RuntimeTask, Key.second);
        }
        if (bActive && !bReplyComplete && Key.first == TaskId)
        {
            // The latest version can have the stored audio already.
            Apply(FNpcifyPerformancePart(Latest), false);
        }
    }

    void FNpcifyPerformancePlayback::Decode(FStream& Stream, const FNpcifyPerformancePart& Chunk)
    {
        const FNpcifyMsgPackValue* Data = Chunk.Value->FindField("data");
        if (Stream.Chunks.size() == 1 && MakeDecoder)
        {
            const FNpcifyMsgPackValue* Mime = Chunk.Value->FindField("mimeType");
            Stream.Decoder = MakeDecoder(Mime ? Mime->AsString() : std::string());
            Stream.Voice = Stream.Decoder ? std::make_shared<FNpcifyLiveVoice>() : nullptr;
        }
        if (Stream.Voice && Data)
        {
            const std::vector<uint8_t> Text = Data->IsString() ? FNpcifyProtocol::DecodeBase64(Data->StringValue) : std::vector<uint8_t>();
            const std::vector<uint8_t>& Bytes = Data->IsString() ? Text : Data->BinaryValue;
            Stream.Decoder->Append(Bytes.data(), Bytes.size(), *Stream.Voice);
        }
    }

    void FNpcifyPerformancePlayback::Feed(const FStreamKey& Key, FStream& Stream)
    {
        if (!bActive || Key.first != TaskId || !Stream.Voice || Stream.bBroken)
        {
            return;
        }
        FNpcifyLiveVoice& Voice = *Stream.Voice;
        const size_t Frames = Voice.GetFrames();
        if (!Stream.bReady || Stream.bStalled)
        {
            const double Fresh = Voice.ToSeconds(Stream.bReady ? Frames - Voice.PlayableFrames : Frames);
            if (!Voice.bEnded && Fresh < (Stream.bReady ? ResumeSeconds : StartSeconds))
            {
                return;
            }
        }
        Stream.bReady = true;
        Stream.bStalled = false;
        Voice.PlayableFrames = Frames;
        Runtime.SetLiveAudio(RuntimeTask, Key.second, Voice.ToSeconds(Frames), Voice.bEnded);
    }

    std::shared_ptr<const FNpcifyLiveVoice> FNpcifyPerformancePlayback::FindVoice(const FStagingDialogueBlock& Block) const
    {
        const auto Stream = Streams.find(FStreamKey(TaskId, Block.Audio.StreamId));
        return bActive && Stream != Streams.end() && Stream->second.bReady ? Stream->second.Voice : nullptr;
    }

    FNpcifyPerformancePlayback::FStream* FNpcifyPerformancePlayback::FindPlayingStream(FStreamKey& OutKey)
    {
        const FStagingDialogueBlock* Block = Runtime.GetStagingPlayer().GetCurrentBlock();
        OutKey = FStreamKey(TaskId, Block ? Block->Audio.StreamId : std::string());
        const auto Stream = Block ? Streams.find(OutKey) : Streams.end();
        return Stream != Streams.end() && Stream->second.bStarted && Stream->second.Voice ? &Stream->second : nullptr;
    }

    bool FNpcifyPerformancePlayback::CheckVoice()
    {
        FStreamKey Key;
        FStream* Stream = FindPlayingStream(Key);
        if (!Stream || Stream->Voice->bEnded)
        {
            return true;
        }
        const double End = Stream->Voice->ToSeconds(Stream->Voice->PlayableFrames);
        if (Runtime.GetStagingPlayer().GetBlockTimeSeconds() < End - 1e-6)
        {
            return true;
        }
        if (Stream->bBroken)
        {
            const std::string Message = Stream->Message;
            Fail("AUDIO_LOAD", Message.empty() ? "The speech audio did not load." : Message, false);
            return false;
        }
        Stream->bStalled = true;
        Feed(Key, *Stream);
        return true;
    }

    bool FNpcifyPerformancePlayback::FailStoredAudio(const std::string& InRuntimeTask, const std::string& InBlockId)
    {
        if (!bActive || InRuntimeTask != RuntimeTask)
        {
            return false;
        }
        LostBlocks.insert(InBlockId);
        return true;
    }

    void FNpcifyPerformancePlayback::Forward(const FStreamKey& Key, const FNpcifyPerformancePart& Chunk)
    {
        if (!bActive || Key.first != TaskId)
        {
            return;
        }
        FNpcifyMsgPackValue Event = *Chunk.Value;
        Event.MapValue["type"] = FNpcifyMsgPackValue::MakeString("speech_chunk");
        Event.MapValue["taskId"] = FNpcifyMsgPackValue::MakeString(RuntimeTask);
        Event.MapValue["streamId"] = FNpcifyMsgPackValue::MakeString(Key.second);
        Runtime.HandleStreamEvent(Event);
    }

    void FNpcifyPerformancePlayback::ForwardEnd(const FStreamKey& Key, const FStream& Stream)
    {
        if (bActive && Key.first == TaskId && (Stream.bComplete || Stream.bBroken))
        {
            Runtime.HandleStreamEvent(FNpcifyMsgPackValue::MakeMap({
                {"type", FNpcifyMsgPackValue::MakeString(Stream.bComplete ? "speech_complete" : "speech_error")},
                {"taskId", FNpcifyMsgPackValue::MakeString(RuntimeTask)},
                {"streamId", FNpcifyMsgPackValue::MakeString(Key.second)},
            }));
        }
    }

    void FNpcifyPerformancePlayback::CheckAudio()
    {
        const FNpcifyStagingPlayer& Player = Runtime.GetStagingPlayer();
        const FStagingDialogueBlock* Block = Runtime.FindBlockWithoutAudio(RuntimeTask);
        FStreamKey Key;
        const FStream* Playing = FindPlayingStream(Key);
        if (!Block || (Player.IsPlaying() && !Player.IsWaitingForBlock()) || (Playing && !Playing->Voice->bEnded))
        {
            return;
        }
        if (LostBlocks.count(Block->Id) > 0)
        {
            Fail("AUDIO_LOAD", "The stored speech audio did not load.");
            return;
        }
        if (Block->Audio.Type != "stream" && !Block->Audio.Url.empty())
        {
            return;
        }
        const auto Stream = Streams.find(FStreamKey(TaskId, Block->Audio.StreamId));
        const bool bKnown = !Block->Audio.StreamId.empty();
        const bool bBroken = Stream != Streams.end() && Stream->second.bBroken;
        if ((bBroken && Stream->second.bFailed) || (bReplyComplete && (!bKnown || bBroken)))
        {
            const std::string Message = bBroken ? Stream->second.Message : std::string();
            Fail("AUDIO_LOAD", Message.empty() ? "The speech audio did not load." : Message);
        }
    }

    void FNpcifyPerformancePlayback::Fail(const std::string& Code, const std::string& Message, bool bBlockPlayed)
    {
        if (bBlockPlayed)
        {
            EndBlock();
        }
        Halt();
        Push(ENpcifyPerformanceEvent::Failed, Message);
        Events.back().Code = Code;
    }

    void FNpcifyPerformancePlayback::Halt()
    {
        if (!bActive)
        {
            return;
        }
        Position = GetPosition();
        bAnimated = FirstAnimation >= 0.0 && Position >= FirstAnimation;
        bActive = false;
        bDecodeFailed = false;
        BlockId.clear();
        Latest = FNpcifyPerformancePart();
        Runtime.CancelStreamTurn(RuntimeTask);
        Runtime.StopSpeaking();
        Runtime.ResumePlayback();
        Runtime.GetExpressions().EndCues();
    }

    bool FNpcifyPerformancePlayback::Stop(bool bDiscardStreams)
    {
        Halt();
        Events.clear();
        BlockId.clear();
        if (bDiscardStreams)
        {
            Streams.clear();
            Runtime.GetLiveMotion().Discard();
        }
        const bool bWasAnimated = bAnimated;
        bAnimated = false;
        return bWasAnimated;
    }

    double FNpcifyPerformancePlayback::GetPosition() const
    {
        return bActive && Runtime.GetStagingPlayer().IsPlaying() ? Runtime.GetStagingPlayer().GetTimeSeconds() : Position;
    }

    void FNpcifyPerformancePlayback::Poll()
    {
        if (!bActive)
        {
            return;
        }
        Position = GetPosition();
        if (bDecodeFailed)
        {
            Fail("AUDIO_DECODE", "The speech audio could not be decoded.");
            return;
        }
        const FStagingDialogueBlock* Block = Runtime.GetStagingPlayer().GetCurrentBlock();
        if (Block && Block->Type != "speech")
        {
            Block = nullptr;
        }
        if (!BlockId.empty() && (!Block || Block->Id != BlockId))
        {
            EndBlock();
        }
        if (Block)
        {
            if (BlockId.empty())
            {
                BlockId = Block->Id;
                bCuesOld = true;
                Shown = 0;
                Push(ENpcifyPerformanceEvent::SpeechStarted, BlockId);
            }
            if (bCuesOld)
            {
                bCuesOld = false;
                Cues = BuildCharacterCues(*Block);
            }
            const auto Next = std::upper_bound(Cues.begin(), Cues.end(), Runtime.GetStagingPlayer().GetBlockTimeSeconds());
            const int Count = static_cast<int>(Next - Cues.begin());
            if (Count > Shown)
            {
                Shown = Count;
                Push(ENpcifyPerformanceEvent::TextRevealed, BlockId, Count);
            }
        }
        if (CheckVoice())
        {
            CheckAudio();
        }
        // The game stopped the speech by another way.
        bActive = bActive && Runtime.IsPlaybackActive();
    }

    void FNpcifyPerformancePlayback::EndBlock()
    {
        if (BlockId.empty())
        {
            return;
        }
        const int Length = static_cast<int>(Cues.size());
        if (Shown < Length)
        {
            Push(ENpcifyPerformanceEvent::TextRevealed, BlockId, Length);
        }
        Push(ENpcifyPerformanceEvent::SpeechEnded, BlockId);
        BlockId.clear();
    }

    void FNpcifyPerformancePlayback::Push(ENpcifyPerformanceEvent Type, const std::string& Text, int Count)
    {
        Events.push_back({Type, Text, Count, ""});
    }

    bool FNpcifyPerformancePlayback::TakeEvent(FNpcifyPerformanceEvent& Out)
    {
        if (Events.empty())
        {
            return false;
        }
        Out = std::move(Events.front());
        Events.pop_front();
        return true;
    }
}
