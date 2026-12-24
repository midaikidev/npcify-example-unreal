#pragma once

#include "Core/NpcifyCharacterRuntime.h"
#include "Core/NpcifyLiveVoice.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Npcify
{
    /** A timeline, a speech chunk or motion frames of a packet, with the IDs of the reply that it belongs to. */
    struct FNpcifyPerformancePart
    {
        std::shared_ptr<const FNpcifyMsgPackValue> Value;
        std::string TaskId;
        std::string StagingId;
    };

    enum class ENpcifyPerformanceEvent : uint8_t
    {
        Started,
        SpeechStarted,
        /** Count: the Unicode code points of the block that show. */
        TextRevealed,
        SpeechEnded,
        ToolCall,
        Finished,
        Failed,
    };

    struct FNpcifyPerformanceEvent
    {
        ENpcifyPerformanceEvent Type = ENpcifyPerformanceEvent::Started;
        /** The block, the tool call or the error message. */
        std::string Text;
        int Count = 0;
        /** Failed: AUDIO_LOAD, AUDIO_DECODE or INVALID. */
        std::string Code;
    };

    /**
     * Plays the replies that an application gives, on a character runtime. The application has the
     * conversation with the server and decides what plays; here are the clock, the voice, the
     * mouth, the face and the motion. The events wait in a queue: the engine sends them one time in
     * a frame.
     */
    class FNpcifyPerformancePlayback
    {
    public:
        /** The voice that must be there before a block starts: the first part that the server publishes has it. */
        static constexpr double StartSeconds = 0.8;
        /** The new voice that must be there before a block that ran out of voice goes on. */
        static constexpr double ResumeSeconds = 0.3;

        /**
         * A decoder for the audio of a stream, by its MIME type. Without it, or when it returns null, a
         * block starts when its whole audio is there.
         */
        std::function<std::unique_ptr<INpcifyVoiceDecoder>(const std::string& MimeType)> MakeDecoder;

        /** Puts its own handlers around OnAudioBlock, OnSpeechEnd and OnToolCall of the runtime: make it after they are set. */
        explicit FNpcifyPerformancePlayback(FNpcifyCharacterRuntime& InRuntime);

        /** Stops the reply that plays and plays this one. Returns its number (more than 0). */
        int64_t Play(const FNpcifyPerformancePart& Timeline, bool bComplete, bool bInSilent);
        /** The next version of the reply that plays. It can only add dialogue, or let the pending block grow. */
        void Update(const FNpcifyPerformancePart& Timeline, bool bComplete);
        /** A speech_chunk event of the reply InTaskId. It can come before that reply plays. */
        void AppendAudio(const std::string& InTaskId, const std::string& StreamId, const FNpcifyPerformancePart& Chunk);
        void CompleteAudio(const std::string& InTaskId, const std::string& StreamId);
        /**
         * The block of this stream plays its stored audio. Without it the reply fails when the clock
         * comes to the block. Only the complete reply decides that for a stream that missed a chunk.
         */
        void FailAudio(const std::string& InTaskId, const std::string& StreamId, const std::string& Message);
        /** A stored audio did not load. False when it is not of the reply that plays. */
        bool FailStoredAudio(const std::string& InRuntimeTask, const std::string& InBlockId);
        /** The voice of a block that starts, when it can still arrive: the engine plays it as it grows. */
        std::shared_ptr<const FNpcifyLiveVoice> FindVoice(const FStagingDialogueBlock& Block) const;
        /** The engine cannot decode the audio of the block that starts: the reply fails at the next Poll. */
        void FailDecode() { bDecodeFailed = bActive; }
        /**
         * Stops without an event. With bDiscardStreams all data that came before goes, also when the server
         * runs the same reply again. True when an animation of the reply (also of one that failed) had started.
         */
        bool Stop(bool bDiscardStreams);

        /** Call it after each Tick of the runtime. */
        void Poll();
        bool TakeEvent(FNpcifyPerformanceEvent& Out);

        int64_t GetId() const { return Id; }
        bool IsActive() const { return bActive; }
        bool IsSilent() const { return bActive && bSilent; }
        /** The clock of the reply in seconds. It keeps its last value after the end. */
        double GetPosition() const;

    private:
        /** The reply and the stream. */
        using FStreamKey = std::pair<std::string, std::string>;

        struct FStream
        {
            std::vector<FNpcifyPerformancePart> Chunks;
            bool bComplete = false;
            /** A chunk is missing: the complete reply can have stored audio. */
            bool bBroken = false;
            /** The client gave it up. */
            bool bFailed = false;
            std::string Message;
            std::unique_ptr<INpcifyVoiceDecoder> Decoder;
            std::shared_ptr<FNpcifyLiveVoice> Voice;
            /** In the reply that plays: its block can start, it started, and it ran out of voice. */
            bool bReady = false;
            bool bStarted = false;
            bool bStalled = false;
        };

        void Apply(const FNpcifyPerformancePart& Timeline, bool bComplete);
        void Forward(const FStreamKey& Key, const FNpcifyPerformancePart& Chunk);
        void ForwardEnd(const FStreamKey& Key, const FStream& Stream);
        void BreakStream(const FStreamKey& Key);
        void Decode(FStream& Stream, const FNpcifyPerformancePart& Chunk);
        /** Tells the runtime how much of the voice can play. */
        void Feed(const FStreamKey& Key, FStream& Stream);
        /** The live stream of the block that plays, or null. */
        FStream* FindPlayingStream(FStreamKey& OutKey);
        /** Notes that the clock came to the end of the voice so far. False when the reply failed there. */
        bool CheckVoice();
        /** Fails the reply when its clock waits for a block whose audio cannot come. */
        void CheckAudio();
        void Fail(const std::string& Code, const std::string& Message, bool bBlockPlayed = true);
        void Halt();
        void EndBlock();
        void Push(ENpcifyPerformanceEvent Type, const std::string& Text = "", int Count = 0);

        FNpcifyCharacterRuntime& Runtime;
        std::map<FStreamKey, FStream> Streams;
        std::deque<FNpcifyPerformanceEvent> Events;
        int64_t Id = 0;
        /** The name of the reply on the runtime: a reply can play again under the same server ID. */
        std::string RuntimeTask;
        std::string TaskId;
        std::string StagingId;
        int64_t Revision = 0;
        bool bActive = false;
        bool bSilent = false;
        bool bReplyComplete = false;
        bool bDecodeFailed = false;
        /** An animation of the reply had started when it stopped. */
        bool bAnimated = false;
        FNpcifyPerformancePart Latest;
        /** The blocks whose stored audio did not load. */
        std::set<std::string> LostBlocks;
        double FirstAnimation = -1.0;
        double Position = 0.0;
        std::string BlockId;
        /** When each code point of the block shows. A new version of the reply makes them again. */
        std::vector<double> Cues;
        bool bCuesOld = false;
        int Shown = 0;
    };
}
