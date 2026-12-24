#pragma once

#include "Core/NpcifyProtocol.h"
#include "Core/NpcifySileroVad.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Streamed voice input (docs/voice-input.md, "Streaming"): the speech:* events on the
// conversation socket, and the open microphone of an actor host. Engine-independent C++17.
namespace Npcify
{
    class FNpcifyConversationSession;

    /** Interleaved float samples at any rate to 16 kHz mono 16-bit, frame by frame, without a seam. */
    class FNpcifyPcmStream
    {
    public:
        void Reset();
        /** Appends the converted samples of these frames to Out. */
        void Push(const float* Interleaved, size_t FrameCount, int32_t Channels, int32_t InputRate, std::vector<int16_t>& Out);

    private:
        double Position = 0.0;
        double Sum = 0.0;
        int32_t Count = 0;
        int32_t Rate = 0;
    };

    /**
     * The numbers of the open microphone (docs/voice-input.md, "Godot actor host"). The start and end of
     * speech: FNpcifyVadRule with the Silero detector; the energy values below without it.
     */
    struct FNpcifyOpenMicSettings
    {
        /** Audio before the start of speech that goes with the utterance. */
        int32_t PreRollMs = 300;
        /** Voiced time without a break before an utterance starts (no audio goes out before). */
        int32_t OnsetMs = 300;
        /** The lowest level (RMS, 0 to 1) that counts as voiced. */
        float MinLevel = 0.02f;
        /** Voiced: the level is at least this times the noise floor. */
        float OnsetRatio = 3.0f;
        /** Inside an utterance, voiced is at least this times the floor (and 0.7 of MinLevel). */
        float ReleaseRatio = 2.0f;
        /** Silence that ends an utterance. */
        int32_t EndSilenceMs = 800;
        int32_t MaxUtteranceMs = 30000;
        /** Audio that is dropped after the character stops speaking (the end of her own voice; the web's guard). */
        int32_t TailMs = 500;
        /** Empty recognitions in a row after which the open microphone switches itself off. */
        int32_t MaxEmptyResults = 3;
    };

    enum class ENpcifyOpenMicState : uint8_t
    {
        Off,
        /** Waits for speech. */
        Listening,
        /** An utterance streams to the server. */
        Hearing,
        /** The server recognizes the utterance. */
        Recognizing,
        /** The character speaks or the session is paused: the audio is dropped. */
        Held,
        /** The game paused the open microphone: no audio, no utterance, the input device can close. */
        Paused,
    };

    const char* OpenMicStateName(ENpcifyOpenMicState State);

    /**
     * The open microphone of an actor host over 16 kHz mono audio. It cuts one utterance at a time with
     * the Silero detector (UseSilero; the web's hands-free rule) or, without it, an energy detector;
     * nothing goes to the server before the start of speech, so a short noise costs no recognition.
     * While the character speaks (Held) the audio is dropped: no echo of her own voice and no barge-in.
     */
    class FNpcifyOpenMic
    {
    public:
        static constexpr int32_t BlockSamples = 320;
        static constexpr int32_t BlockMs = 20;

        explicit FNpcifyOpenMic(const FNpcifyOpenMicSettings& InSettings = FNpcifyOpenMicSettings()) : Settings(InSettings) {}

        std::function<void(const std::vector<int16_t>& PreRoll)> OnUtteranceStart;
        std::function<void(const std::vector<int16_t>& Pcm)> OnUtteranceAudio;
        std::function<void()> OnUtteranceEnd;
        /** The utterance stops without recognition (the character started to speak). */
        std::function<void()> OnUtteranceCancel;
        std::function<void(ENpcifyOpenMicState)> OnState;
        /** The open microphone switched itself off: `empty_results` or a refusal code. */
        std::function<void(const std::string& Reason)> OnSwitchedOff;

        void Enable(bool bEnabled);
        bool IsEnabled() const { return State != ENpcifyOpenMicState::Off; }
        /** Call each frame: true while the character speaks or the loop is paused. */
        void SetHeld(bool bHeld);
        /**
         * The Silero detector from its weights (silero_vad_16k.bin). False with an error when they do not
         * load: the open microphone keeps the energy detector.
         */
        bool UseSilero(const uint8_t* Weights, size_t Size, std::string& OutError);
        /** "silero" or "energy": the detector that cuts the utterances. */
        const char* DetectorName() const { return Vad ? "silero" : "energy"; }
        /**
         * The game's pause. Pausing cancels an utterance that streams (nothing of it goes to recognition);
         * a recognition that was sent finishes. Continuing starts clean: no audio from before the pause.
         */
        void SetPaused(bool bPaused);
        bool IsPaused() const { return bPaused; }
        /**
         * A new audio stream (the input device opened again, or push-to-talk took the audio): no samples and no
         * detector state of the stream before, and the guard. The state and the pause do not change.
         */
        void NewStream();
        /** 16 kHz mono samples. */
        void Push(const int16_t* Pcm, size_t Count);
        /** The text of the utterance; an empty text counts against MaxEmptyResults. */
        void Recognized(const std::string& Text);
        /** The recognition failed. bFinal: a refusal that the next utterance gets too (switch off). */
        void RecognitionFailed(const std::string& Code, bool bFinal);

        ENpcifyOpenMicState GetState() const { return State; }
        float GetFloor() const { return Floor; }
        const FNpcifyOpenMicSettings& GetSettings() const { return Settings; }

    private:
        void Block(const int16_t* Samples);
        /** One 32 ms frame of the Silero detector. */
        void VadFrame(const int16_t* Samples);
        void SetState(ENpcifyOpenMicState Next);
        void AfterUtterance();

        FNpcifyOpenMicSettings Settings;
        /** The state that waits for speech: Paused, Held or Listening. */
        ENpcifyOpenMicState WaitState() const;

        ENpcifyOpenMicState State = ENpcifyOpenMicState::Off;
        bool bHeld = false;
        bool bPaused = false;
        float Floor = -1.0f;
        int32_t VoicedRunMs = 0;
        int32_t SilenceRunMs = 0;
        int32_t UtteranceMs = 0;
        int32_t TailLeftMs = 0;
        int32_t EmptyResults = 0;
        std::vector<int16_t> Partial;
        std::deque<std::vector<int16_t>> PreRoll;
        std::unique_ptr<FNpcifySileroVad> Vad;
    };

    /**
     * One recognition at a time over `speech:start`, `speech:audio`, `speech:stop` and
     * `speech:cancel` with `send: false`: the server recognizes, and the host sends the text as
     * a perception. The engine calls Tick each frame with the socket.
     */
    class FNpcifySpeechStream
    {
    public:
        static constexpr int64_t StartTimeoutMs = 8000;
        static constexpr int64_t StopTimeoutMs = 20000;
        /** 100 ms of 16 kHz 16-bit mono. */
        static constexpr size_t FrameBytes = 3200;

        /** The recognized text (empty when nothing was recognized). */
        std::function<void(const std::string& Text)> OnText;
        /**
         * A code: SPEECH_DISCONNECTED, SPEECH_TIMEOUT, or the server's code (HANDS_FREE_NOT_ALLOWED,
         * INSUFFICIENT_POINTS, ...). Details: the whole refused acknowledgement of `speech:start` or
         * `speech:stop`; an empty map for a code of the SDK.
         */
        std::function<void(const std::string& Code, const FNpcifyMsgPackValue& Details)> OnFailed;

        /**
         * True for a refusal that the next recognition gets too: the open microphone switches off. For the
         * perception of a companion (bPerception) the server's list (companion-perception contract, "7b"):
         * points, rate limits and a session that does not run are not final.
         */
        static bool IsFinalRefusal(const std::string& Code, bool bPerception = false);
        /** The last recognition asked for `perception: true`. */
        bool IsPerception() const { return bPerception; }

        /**
         * Starts a recording; false while another one runs. bPerception: the autonomous perception of a
         * companion host (`perception: true`, docs/voice-input.md).
         */
        bool Begin(const std::string& ConversationId, const std::string& Language, bool bHandsFree, const std::string& RequestId,
            bool bPerception = false);
        void Audio(const std::vector<int16_t>& Pcm);
        /** The end of the recording: the server recognizes it. */
        void End();
        /** The same as Abandon(): a cancelled recording gives no text, no failure and no timeout. */
        void Cancel();
        /**
         * Ends the recording at once: a socket has one speech stream (docs/voice-input.md). Begin can start the next
         * recording now. The next Tick sends speech:cancel for a session that the server opened; a start that waits
         * for its answer holds the next speech:start until that answer comes (and its session is cancelled), at
         * most StartTimeoutMs. A late acknowledgement of the old recording is ignored: no OnText, OnFailed or timeout.
         */
        void Abandon();
        bool IsBusy() const { return Phase != EPhase::Idle; }
        /** The recording that runs sent its speech:start (the socket was connected). */
        bool IsStarted() const { return IsBusy() && bStartSent; }

        void Tick(FNpcifyConversationSession* Socket, int64_t NowMs);
        bool Ack(int64_t Id, const std::string& Json);
        void Disconnected();

    private:
        enum class EPhase : uint8_t { Idle, Starting, Streaming, Stopping };

        void Fail(const std::string& Code, const FNpcifyMsgPackValue& Details = FNpcifyMsgPackValue::MakeMap({}));
        void SendAudio(FNpcifyConversationSession* Socket, bool bAll);

        EPhase Phase = EPhase::Idle;
        std::string ConversationId;
        std::string Language;
        std::string RequestId;
        std::string SessionId;
        /** The server session of an abandoned recording that still gets its speech:cancel. */
        std::string AbandonedSessionId;
        /** The acknowledgement of an abandoned speech:start that has not come: its session gets a cancel. */
        int64_t AbandonedAckId = -1;
        int64_t AbandonedDeadline = 0;
        bool bHandsFree = false;
        bool bPerception = false;
        bool bStartSent = false;
        bool bEndRequested = false;
        int64_t AckId = -1;
        int64_t Deadline = 0;
        int64_t Sequence = 0;
        int64_t NowMs = 0;
        std::vector<uint8_t> Pending;
    };
}
