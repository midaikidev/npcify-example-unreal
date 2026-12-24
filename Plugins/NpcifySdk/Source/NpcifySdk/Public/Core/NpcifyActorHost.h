#pragma once

#include "Core/NpcifyActorWire.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace Npcify
{
    class FNpcifyConversationSession;

    /** The state of an environment host session, as the engine shows it. */
    enum class ENpcifyActorHostState : uint8_t
    {
        /** Not started. */
        Idle,
        /** The first connection. */
        Connecting,
        /** The session exists; the loop makes no turn. */
        Paused,
        /** The loop runs. */
        Running,
        /** The session was lost; the host connects again. */
        Reconnecting,
        /** A final error ended the session (see the error code). */
        Stopped,
        /** The game stopped the session. */
        Closed,
    };

    const char* ActorHostStateName(ENpcifyActorHostState State);

    /** What the host plays now: it goes into each state report. */
    struct FNpcifyActorHostPlayback
    {
        /** The staging that plays or waits to play; empty when playback has ended. */
        std::string StagingId;
        /** 1 while a reply plays or failed; else 0. */
        double CognitiveLoad = 0.0;
    };

    /** Outcomes of a perception (`OnPerceptionResult`). Only `accepted` of a principal line is not final. */
    namespace ActorOutcome
    {
        constexpr const char* Accepted = "accepted";
        constexpr const char* Answered = "answered";
        constexpr const char* Refused = "refused";
        constexpr const char* Expired = "expired";
        constexpr const char* Failed = "failed";
        constexpr const char* Interrupted = "interrupted";
        constexpr const char* Dropped = "dropped";
    }

    /** Error codes of the host that the server does not send. */
    namespace ActorHostCodes
    {
        constexpr const char* IdleOffUnsupported = "ACTOR_IDLE_OFF_UNSUPPORTED";
        constexpr const char* StateRefused = "ACTOR_STATE_REFUSED";
        constexpr const char* QueueFull = "queue_full";
        constexpr const char* ConnectionFailed = "ACTOR_CONNECTION_FAILED";
        constexpr const char* IntentResultRefused = "ACTOR_INTENT_RESULT_REFUSED";
    }

    /**
     * One environment host of the Actor Protocol (docs/actor-protocol.md, ADR 0014 and 0015) on a
     * Socket.IO connection that the engine owns: connect with `hostControl`, the state heartbeat,
     * perceptions, control, intents, and the recovery of a lost session. The engine calls Tick
     * each frame with the socket and the Unix time; the session sends only from Tick.
     *
     * Principal lines (the person for whom the host works) are never lost without an outcome:
     * the session holds them while the character speaks, while a turn generates and while the
     * loop is paused, sends them together when the host is idle, and reports `answered` with the
     * staging of the turn that started next. A lost session sends them again on the next one.
     */
    class FNpcifyActorHostSession
    {
    public:
        static constexpr int64_t StateIntervalMs = 2000;
        /** A companion reports every 5 s when nothing changes (at once after a change). */
        static constexpr int64_t CompanionStateIntervalMs = 5000;
        static constexpr int64_t ConnectTimeoutMs = 20000;
        static constexpr int64_t RequestTimeoutMs = 8000;
        static constexpr int64_t RefusalWindowMs = 45000;
        static constexpr int64_t RefusalRetryMs = 3000;
        static constexpr int64_t DrainingRetryMs = 1000;
        static constexpr int64_t MaxBackoffMs = 15000;
        static constexpr size_t MaxHeldLines = 8;
        static constexpr int64_t MaxHeldLineAgeMs = 600000;
        static constexpr int64_t PrincipalTtlMs = 30000;
        /** A line that was accepted and whose turn did not start in this time expired on the server. */
        static constexpr int64_t AnswerWaitMs = PrincipalTtlMs + 5000;
        static constexpr size_t MaxAmbient = 64;
        static constexpr int RefusedStatesBeforeError = 3;
        /**
         * A companion waits at least a random 1 to 5 s before each new connect (after a drain, a
         * lost socket or a refused connect): a release restarts the server, and every pet
         * connects at once otherwise.
         */
        static constexpr int64_t CompanionJitterMinMs = 1000;
        static constexpr int64_t CompanionJitterMaxMs = 5000;

        /** What the engine plays now. Without it the host reports no playback. */
        std::function<FNpcifyActorHostPlayback()> ReportPlayback;
        /** A command to play: staging, stream, reaction or lifecycle. */
        std::function<void(const FNpcifyActorCommand&)> OnCommand;
        /** An intent of the character; answer it with AnswerIntent. */
        std::function<void(const FNpcifyActorCommand&)> OnIntent;
        /** The session changed (a lost or a new session): stop the playback of the old one. */
        std::function<void()> OnReset;
        std::function<void(ENpcifyActorHostState, const FNpcifyActorStatus&)> OnState;
        /**
         * An error: its code, and the whole payload of the server (`actor:error`, or the refused
         * acknowledgement) with fields that this SDK does not know. An error of the SDK itself
         * (for example ACTOR_IDLE_OFF_UNSUPPORTED) has an empty map.
         */
        std::function<void(const std::string& Code, const FNpcifyMsgPackValue& Details)> OnError;
        std::function<void(const std::string& EventId, const std::string& Outcome, const std::string& Detail)> OnPerceptionResult;
        /** True from the send of a principal line to the start of its turn (the character thinks). */
        std::function<void(bool bWaiting)> OnAnswerWait;
        /** Why a session ends or a request is refused, for logs. */
        std::function<void(const std::string& Message)> OnLog;

        /** Starts a host session. bRun: send `resume` after the first state. Returns an error text or empty. */
        std::string Start(const FNpcifyActorConnectOptions& Options, bool bRun);
        /** Sends `stop` when a session exists and ends the host. The engine then closes the socket. */
        void Stop();
        /** Ends the host without a message to the server. */
        void Close();

        void Resume();
        void Pause();
        /** Stops the current reply and generation; the mode (paused or running) stays. */
        void Interrupt();

        /**
         * Queues one perception and returns its event ID (a new one when the event has none).
         * Returns an empty string and sets OutError when the perception is not valid or the
         * host is not active.
         */
        std::string Perceive(FNpcifyActorPerception Event, std::string* OutError = nullptr);
        bool AnswerIntent(const std::string& IntentId, const std::string& Status, const std::string& Summary, bool bQuiet,
            std::string* OutError = nullptr);

        void SetSituation(const std::string& Situation);
        /**
         * The mute of the person ("Mute voice" of the web chat). A companion sends it at each
         * connect and in a state report until the server accepted it; the server makes the next
         * turns without speech. Another host sends nothing: the game mutes its playback.
         */
        void SetSilent(bool bInSilent);
        bool IsSilent() const { return bSilent; }
        /** The mute that the server has for this session (a companion), or -1 without a session. */
        int GetServerSilent() const { return HasSession() ? ServerSilent : -1; }
        void SetHostLoad(double Load);
        void SetActiveEntityCount(int64_t Count);
        /** Sends the state in the next tick (after a change of playback). */
        void SyncSoon() { bSyncSoon = true; }

        void Tick(FNpcifyConversationSession* Socket, int64_t NowMs);
        bool Ack(int64_t Id, const std::string& Json);
        void Event(const std::string& Name, const std::string& Json, const std::vector<std::vector<uint8_t>>& Attachments = {});
        /** The socket closed: the session is lost and the host connects again. */
        void Disconnected();
        /** The server refused the socket's credential: the host ends with that code. */
        void Refused(const std::string& Code);

        ENpcifyActorHostState GetState() const { return State; }
        const FNpcifyActorStatus& GetStatus() const { return Status; }
        const std::string& GetConversationId() const { return Options.ConversationId; }
        const std::string& GetSessionId() const { return SessionId; }
        const std::string& GetLastError() const { return LastError; }
        /** True from Start to Stop or a final error. */
        bool IsActive() const;
        /** True while the host needs the socket. */
        bool WantsSocket() const { return IsActive() || bStopPending; }
        size_t GetHeldLineCount() const;
        bool IsCompanion() const { return Options.bCompanion; }
        /** A random delay in [CompanionJitterMinMs, CompanionJitterMaxMs]. */
        static int64_t CompanionJitterMs();
        int64_t GetLastCommandSequence() const { return LastCommandSequence; }

    private:
        enum class ERequest : uint8_t { Connect, State, Perceptions, Control, IntentResult };
        enum class ELineStage : uint8_t { Held, InFlight, Awaiting };

        struct FRequest
        {
            ERequest Kind = ERequest::State;
            int64_t Deadline = 0;
            std::vector<std::string> EventIds;
            std::string Detail;
            std::string SessionId;
        };

        struct FLine
        {
            FNpcifyActorPerception Perception;
            ELineStage Stage = ELineStage::Held;
            int64_t QueuedAt = 0;
            int64_t AwaitSince = 0;
        };

        struct FAnswer
        {
            std::string IntentId;
            std::string Status;
            std::string Summary;
            bool bQuiet = false;
        };

        bool HasSession() const { return !SessionId.empty(); }
        bool IsIdleForLines(const FNpcifyActorHostPlayback& Playback) const;
        void Send(FNpcifyConversationSession* Socket, ERequest Kind, const std::string& Event, const std::string& Json,
            int64_t Timeout, std::vector<std::string> EventIds = {}, std::string Detail = std::string());
        void SendState(FNpcifyConversationSession* Socket);
        void SendLines(FNpcifyConversationSession* Socket);
        void SendAmbient(FNpcifyConversationSession* Socket);
        void SendControl(FNpcifyConversationSession* Socket);
        void ExpireLines();
        void OnConnectAck(bool bOk, const FNpcifyMsgPackValue& Data, const std::string& Error, const FNpcifyMsgPackValue& Answer);
        void OnPerceptionsAck(const FRequest& Request, bool bOk, const FNpcifyMsgPackValue& Data, const std::string& Error);
        void ApplyStatus(const FNpcifyActorStatus& Next);
        void HandleCommand(const FNpcifyActorCommand& Command);
        void AnswerLines(const std::string& StagingId);
        void FinishAwaiting(const char* Outcome, const std::string& Detail);
        /**
         * Ends the lines of a refused turn. The server names them in `lines` (ADR 0020); the
         * other lines wait for the next turn. Without `lines`, every waiting line ends.
         */
        void FinishRefusedTurn(const char* Outcome, const std::string& Code, const FNpcifyMsgPackValue& Argument);
        /** The delay before a new connect: at least the companion jitter for a companion. */
        int64_t RetryDelayMs(int64_t BaseMs) const;
        int64_t NextBackoffMs();
        void LoseSession(int64_t RetryInMs, const std::string& Reason);
        void Finish(ENpcifyActorHostState Final, const std::string& Code,
            const FNpcifyMsgPackValue& Details = FNpcifyMsgPackValue::MakeMap({}));
        void ReportError(const std::string& Code, const FNpcifyMsgPackValue& Details = FNpcifyMsgPackValue::MakeMap({}));
        void SetState(ENpcifyActorHostState Next);
        void Result(const std::string& EventId, const char* Outcome, const std::string& Detail = std::string());
        void UpdateAnswerWait();
        bool HasAwaiting() const;

        FNpcifyActorConnectOptions Options;
        ENpcifyActorHostState State = ENpcifyActorHostState::Idle;
        FNpcifyActorStatus Status;
        std::string SessionId;
        /** The session that ended last: its error code comes after its `stopped` status. */
        std::string LostSessionId;
        /** A `stopped` status waits one tick for its error code (a final code ends the host). */
        bool bStoppedPending = false;
        std::string LastError;
        std::string Situation;
        bool bSilent = false;
        /** The mute of the session on the server: from the connect, then from each accepted state. */
        int ServerSilent = 0;
        bool bConnectSilent = false;
        double HostLoad = 0.0;
        int64_t ActiveEntityCount = 1;

        bool bWantRunning = true;
        bool bInterruptPending = false;
        bool bStopPending = false;
        bool bFirstStateAccepted = false;
        bool bSyncSoon = false;
        bool bStateInFlight = false;
        bool bControlInFlight = false;
        bool bConnectInFlight = false;
        bool bLinesInFlight = false;
        bool bAnswerWait = false;
        bool bStateRefusalReported = false;
        int RefusedStates = 0;
        int Attempt = 0;
        int64_t NowMs = 0;
        int64_t NextConnectAt = 0;
        int64_t RefusalSince = 0;
        int64_t NextStateAt = 0;
        int64_t StateSequence = 0;
        int64_t LastCommandSequence = 0;
        std::map<int64_t, FRequest> Requests;
        std::deque<FLine> Lines;
        std::deque<FLine> Ambient;
        std::deque<FAnswer> Answers;
        ENpcifyActorHostState LastReportedState = ENpcifyActorHostState::Idle;
        std::string LastReportedKey;
    };
}
