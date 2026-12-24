#include "Core/NpcifyActorHost.h"

#include "Core/NpcifySocketIo.h"

#include <algorithm>
#include <exception>
#include <random>
#include <utility>

namespace Npcify
{
    const char* ActorHostStateName(ENpcifyActorHostState State)
    {
        switch (State)
        {
        case ENpcifyActorHostState::Connecting: return "connecting";
        case ENpcifyActorHostState::Paused: return "paused";
        case ENpcifyActorHostState::Running: return "running";
        case ENpcifyActorHostState::Reconnecting: return "reconnecting";
        case ENpcifyActorHostState::Stopped: return "stopped";
        case ENpcifyActorHostState::Closed: return "closed";
        default: return "idle";
        }
    }

    bool FNpcifyActorHostSession::IsActive() const
    {
        return State == ENpcifyActorHostState::Connecting || State == ENpcifyActorHostState::Paused ||
            State == ENpcifyActorHostState::Running || State == ENpcifyActorHostState::Reconnecting;
    }

    std::string FNpcifyActorHostSession::Start(const FNpcifyActorConnectOptions& InOptions, bool bRun)
    {
        const std::string Invalid = FNpcifyActorWire::ValidateConnect(InOptions);
        if (!Invalid.empty())
        {
            return Invalid;
        }
        if (IsActive())
        {
            Close();
        }
        Options = InOptions;
        Options.bHostControl = true;
        bWantRunning = bRun;
        bInterruptPending = false;
        bStopPending = false;
        LastError.clear();
        Lines.clear();
        Ambient.clear();
        Answers.clear();
        Requests.clear();
        SessionId.clear();
        LostSessionId.clear();
        bStoppedPending = false;
        Status = FNpcifyActorStatus();
        bConnectInFlight = bStateInFlight = bControlInFlight = bLinesInFlight = false;
        bFirstStateAccepted = false;
        Attempt = 0;
        RefusalSince = 0;
        NextConnectAt = 0;
        LastCommandSequence = 0;
        LastReportedKey.clear();
        SetState(ENpcifyActorHostState::Connecting);
        return std::string();
    }

    void FNpcifyActorHostSession::Stop()
    {
        if (!IsActive())
        {
            return;
        }
        bStopPending = HasSession();
        Finish(ENpcifyActorHostState::Closed, std::string());
    }

    void FNpcifyActorHostSession::Close()
    {
        bStopPending = false;
        if (IsActive())
        {
            Finish(ENpcifyActorHostState::Closed, std::string());
        }
    }

    void FNpcifyActorHostSession::Resume()
    {
        bWantRunning = true;
    }

    void FNpcifyActorHostSession::Pause()
    {
        bWantRunning = false;
    }

    void FNpcifyActorHostSession::Interrupt()
    {
        if (IsActive())
        {
            bInterruptPending = true;
        }
    }

    std::string FNpcifyActorHostSession::Perceive(FNpcifyActorPerception Event, std::string* OutError)
    {
        auto Fail = [&](const std::string& Error) {
            if (OutError) *OutError = Error;
            return std::string();
        };
        if (!IsActive())
        {
            return Fail("ACTOR_NOT_CONNECTED");
        }
        if (Event.EventId.empty())
        {
            Event.EventId = FNpcifyActorWire::MakeEventId();
        }
        if (Event.OccurredAt <= 0)
        {
            Event.OccurredAt = NowMs;
        }
        if (Event.bPrincipal && Event.TtlMs <= 0)
        {
            Event.TtlMs = PrincipalTtlMs;
        }
        const std::string Invalid = FNpcifyActorWire::ValidatePerception(Event);
        if (!Invalid.empty())
        {
            return Fail(Invalid);
        }
        if (Event.bPrincipal)
        {
            if (GetHeldLineCount() >= MaxHeldLines)
            {
                return Fail(ActorHostCodes::QueueFull);
            }
            Lines.push_back(FLine{std::move(Event), ELineStage::Held, NowMs, 0});
            return Lines.back().Perception.EventId;
        }
        if (Ambient.size() >= MaxAmbient)
        {
            // The oldest ambient observation makes room: it matters least now.
            Result(Ambient.front().Perception.EventId, ActorOutcome::Dropped, ActorHostCodes::QueueFull);
            Ambient.pop_front();
        }
        Ambient.push_back(FLine{std::move(Event), ELineStage::Held, NowMs, 0});
        return Ambient.back().Perception.EventId;
    }

    bool FNpcifyActorHostSession::AnswerIntent(const std::string& IntentId, const std::string& ResultStatus,
        const std::string& Summary, bool bQuiet, std::string* OutError)
    {
        if (!IsActive())
        {
            if (OutError) *OutError = "ACTOR_NOT_CONNECTED";
            return false;
        }
        if (IntentId.empty() || (ResultStatus != "completed" && ResultStatus != "failed" && ResultStatus != "declined"))
        {
            if (OutError) *OutError = "The status must be completed, failed or declined.";
            return false;
        }
        Answers.push_back(FAnswer{IntentId, ResultStatus, Summary, bQuiet});
        return true;
    }

    void FNpcifyActorHostSession::SetSituation(const std::string& InSituation)
    {
        if (InSituation != Situation)
        {
            Situation = InSituation;
            bSyncSoon = true;
        }
    }

    void FNpcifyActorHostSession::SetSilent(bool bInSilent)
    {
        if (bInSilent != bSilent)
        {
            bSilent = bInSilent;
            if (Options.bCompanion) bSyncSoon = true;
        }
    }

    void FNpcifyActorHostSession::SetHostLoad(double Load)
    {
        const double Clamped = Load < 0.0 ? 0.0 : (Load > 1.0 ? 1.0 : Load);
        if (Clamped != HostLoad)
        {
            HostLoad = Clamped;
            bSyncSoon = true;
        }
    }

    void FNpcifyActorHostSession::SetActiveEntityCount(int64_t Count)
    {
        const int64_t Clamped = std::max<int64_t>(0, std::min<int64_t>(10000, Count));
        if (Clamped != ActiveEntityCount)
        {
            ActiveEntityCount = Clamped;
            bSyncSoon = true;
        }
    }

    size_t FNpcifyActorHostSession::GetHeldLineCount() const
    {
        return Lines.size();
    }

    bool FNpcifyActorHostSession::HasAwaiting() const
    {
        for (const FLine& Line : Lines)
        {
            if (Line.Stage != ELineStage::Held) return true;
        }
        return false;
    }

    void FNpcifyActorHostSession::Tick(FNpcifyConversationSession* Socket, int64_t InNowMs)
    {
        NowMs = InNowMs;
        if (bStopPending)
        {
            if (Socket && Socket->IsConnected() && Socket->SendText && !SessionId.empty())
            {
                Socket->SendText(FNpcifySocketIo::Event("actor:control",
                    FNpcifyActorWire::Control(Options.ConversationId, SessionId, "stop")));
            }
            bStopPending = false;
            SessionId.clear();
            return;
        }
        if (!IsActive())
        {
            return;
        }
        if (bStoppedPending)
        {
            // No final code came with the `stopped` status: connect again.
            bStoppedPending = false;
            LoseSession(0, "the server stopped the session");
        }

        // Requests without an answer: a lost answer must not block the host.
        for (auto It = Requests.begin(); It != Requests.end();)
        {
            if (NowMs < It->second.Deadline)
            {
                ++It;
                continue;
            }
            const FRequest Request = It->second;
            It = Requests.erase(It);
            switch (Request.Kind)
            {
            case ERequest::Connect:
                bConnectInFlight = false;
                NextConnectAt = NowMs + RetryDelayMs(NextBackoffMs());
                break;
            case ERequest::State:
                bStateInFlight = false;
                break;
            case ERequest::Control:
                bControlInFlight = false;
                break;
            case ERequest::IntentResult:
                break;
            case ERequest::Perceptions:
                bLinesInFlight = false;
                // Nothing tells whether they arrived: they go again (the event ID dedupes them).
                for (FLine& Line : Lines)
                {
                    if (Line.Stage == ELineStage::InFlight) Line.Stage = ELineStage::Held;
                }
                break;
            }
        }
        ExpireLines();

        if (!Socket || !Socket->IsConnected() || !Socket->SendText)
        {
            return;
        }
        if (!HasSession())
        {
            if (!bConnectInFlight && NowMs >= NextConnectAt)
            {
                // Each connect (also after a reconnect or a takeover) carries the mute of now.
                Options.bSilent = Options.bCompanion && bSilent;
                bConnectSilent = Options.bSilent;
                Send(Socket, ERequest::Connect, "actor:connect", FNpcifyActorWire::Connect(Options), ConnectTimeoutMs);
                bConnectInFlight = true;
            }
            return;
        }

        if (!bStateInFlight && (bSyncSoon || NowMs >= NextStateAt || !bFirstStateAccepted))
        {
            SendState(Socket);
        }
        if (!bFirstStateAccepted)
        {
            return;
        }
        SendControl(Socket);
        while (!Answers.empty())
        {
            const FAnswer Answer = Answers.front();
            Answers.pop_front();
            Send(Socket, ERequest::IntentResult, "actor:intent_result",
                FNpcifyActorWire::IntentResult(Options.ConversationId, SessionId, Answer.IntentId, Answer.Status,
                    Answer.Summary, Answer.bQuiet),
                RequestTimeoutMs, {}, Answer.IntentId);
        }
        SendAmbient(Socket);
        SendLines(Socket);
    }

    void FNpcifyActorHostSession::Send(FNpcifyConversationSession* Socket, ERequest Kind, const std::string& Name,
        const std::string& Json, int64_t Timeout, std::vector<std::string> EventIds, std::string Detail)
    {
        const int64_t Id = Socket->NextAckId++;
        Requests[Id] = FRequest{Kind, NowMs + Timeout, std::move(EventIds), std::move(Detail), SessionId};
        Socket->SendText(FNpcifySocketIo::Event(Name, Json, Id));
    }

    void FNpcifyActorHostSession::SendState(FNpcifyConversationSession* Socket)
    {
        const FNpcifyActorHostPlayback Playback = ReportPlayback ? ReportPlayback() : FNpcifyActorHostPlayback();
        FNpcifyActorStateReport Report;
        Report.Sequence = ++StateSequence;
        Report.ObservedAt = NowMs;
        Report.CognitiveLoad = std::max(Playback.CognitiveLoad, HostLoad);
        Report.StagingId = Playback.StagingId;
        Report.ActiveEntityCount = ActiveEntityCount;
        Report.LastCommandSequence = LastCommandSequence;
        Report.Situation = Situation;
        // A changed mute goes until a state with it is accepted.
        if (Options.bCompanion && (bSilent ? 1 : 0) != ServerSilent) Report.Silent = bSilent ? 1 : 0;
        bSyncSoon = false;
        bStateInFlight = true;
        NextStateAt = NowMs + (Options.bCompanion ? CompanionStateIntervalMs : StateIntervalMs);
        Send(Socket, ERequest::State, "actor:state_sync",
            FNpcifyActorWire::StateSync(Options.ConversationId, SessionId, Report), RequestTimeoutMs, {},
            Report.Silent >= 0 ? "silent:" + std::to_string(Report.Silent) : std::string());
    }

    void FNpcifyActorHostSession::SendControl(FNpcifyConversationSession* Socket)
    {
        if (bControlInFlight)
        {
            return;
        }
        std::string Action;
        if (bInterruptPending)
        {
            bInterruptPending = false;
            Action = "interrupt";
        }
        else if (bWantRunning && Status.State == "paused")
        {
            Action = "resume";
        }
        else if (!bWantRunning && Status.State == "running")
        {
            Action = "pause";
        }
        if (Action.empty())
        {
            return;
        }
        bControlInFlight = true;
        Send(Socket, ERequest::Control, "actor:control",
            FNpcifyActorWire::Control(Options.ConversationId, SessionId, Action), RequestTimeoutMs, {}, Action);
    }

    bool FNpcifyActorHostSession::IsIdleForLines(const FNpcifyActorHostPlayback& Playback) const
    {
        return Status.State == "running" && bWantRunning && !Status.bGenerating && Playback.StagingId.empty() &&
            Playback.CognitiveLoad < 0.6 && !bInterruptPending && !bControlInFlight && !HasAwaiting();
    }

    void FNpcifyActorHostSession::SendLines(FNpcifyConversationSession* Socket)
    {
        if (bLinesInFlight || Lines.empty())
        {
            return;
        }
        const FNpcifyActorHostPlayback Playback = ReportPlayback ? ReportPlayback() : FNpcifyActorHostPlayback();
        if (!IsIdleForLines(Playback))
        {
            return;
        }
        std::vector<FNpcifyActorPerception> Batch;
        std::vector<std::string> Ids;
        for (FLine& Line : Lines)
        {
            if (Line.Stage != ELineStage::Held || Batch.size() >= 8) continue;
            // The server counts the time to live from the send: a held line does not expire there.
            Line.Perception.OccurredAt = NowMs;
            Line.Stage = ELineStage::InFlight;
            Batch.push_back(Line.Perception);
            Ids.push_back(Line.Perception.EventId);
        }
        if (Batch.empty())
        {
            return;
        }
        // The state goes first: the turn reads the newest situation (as in the Web SDK).
        if (!bStateInFlight)
        {
            SendState(Socket);
        }
        bLinesInFlight = true;
        Send(Socket, ERequest::Perceptions, "actor:perceptions",
            FNpcifyActorWire::Perceptions(Options.ConversationId, SessionId, Batch), RequestTimeoutMs, std::move(Ids));
        UpdateAnswerWait();
    }

    void FNpcifyActorHostSession::SendAmbient(FNpcifyConversationSession* Socket)
    {
        if (Ambient.empty())
        {
            return;
        }
        std::vector<FNpcifyActorPerception> Batch;
        std::vector<std::string> Ids;
        while (!Ambient.empty() && Batch.size() < FNpcifyActorWire::MaxBatch)
        {
            Batch.push_back(Ambient.front().Perception);
            Ids.push_back(Ambient.front().Perception.EventId);
            Ambient.pop_front();
        }
        Send(Socket, ERequest::Perceptions, "actor:perceptions",
            FNpcifyActorWire::Perceptions(Options.ConversationId, SessionId, Batch), RequestTimeoutMs, std::move(Ids),
            "ambient");
    }

    void FNpcifyActorHostSession::ExpireLines()
    {
        for (auto It = Lines.begin(); It != Lines.end();)
        {
            const bool bHeldTooLong = It->Stage == ELineStage::Held && NowMs - It->QueuedAt > MaxHeldLineAgeMs;
            const bool bNoTurn = It->Stage == ELineStage::Awaiting && NowMs - It->AwaitSince > AnswerWaitMs;
            if (!bHeldTooLong && !bNoTurn)
            {
                ++It;
                continue;
            }
            const std::string Id = It->Perception.EventId;
            It = Lines.erase(It);
            Result(Id, ActorOutcome::Expired);
        }
        for (auto It = Ambient.begin(); It != Ambient.end();)
        {
            const FNpcifyActorPerception& Event = It->Perception;
            const int64_t Ttl = Event.TtlMs > 0 ? Event.TtlMs : (Event.Salience < 0.6 ? 5000 : 30000);
            if (NowMs - Event.OccurredAt <= Ttl)
            {
                ++It;
                continue;
            }
            const std::string Id = Event.EventId;
            It = Ambient.erase(It);
            Result(Id, ActorOutcome::Expired);
        }
        UpdateAnswerWait();
    }

    void FNpcifyActorHostSession::Disconnected()
    {
        if (IsActive() && (HasSession() || bConnectInFlight))
        {
            LoseSession(0, "the socket closed");
        }
    }

    void FNpcifyActorHostSession::Refused(const std::string& Code)
    {
        if (IsActive())
        {
            Finish(ENpcifyActorHostState::Stopped, Code.empty() ? std::string("ACTOR_ACCESS_DENIED") : Code);
        }
    }

    void FNpcifyActorHostSession::LoseSession(int64_t RetryInMs, const std::string& Reason)
    {
        bStoppedPending = false;
        const bool bHadSession = HasSession();
        if (OnLog) OnLog("The host session " + SessionId + " ended: " + Reason + ". It connects again.");
        if (bHadSession) LostSessionId = SessionId;
        SessionId.clear();
        Status = FNpcifyActorStatus();
        Requests.clear();
        bConnectInFlight = bStateInFlight = bControlInFlight = bLinesInFlight = false;
        bFirstStateAccepted = false;
        bInterruptPending = false;
        LastCommandSequence = 0;
        // A line without a turn goes again on the next session; a new session has no old turn.
        for (FLine& Line : Lines)
        {
            Line.Stage = ELineStage::Held;
        }
        NextConnectAt = NowMs + RetryDelayMs(RetryInMs > 0 ? RetryInMs : NextBackoffMs());
        if (bHadSession && OnReset) OnReset();
        UpdateAnswerWait();
        SetState(ENpcifyActorHostState::Reconnecting);
    }

    int64_t FNpcifyActorHostSession::NextBackoffMs()
    {
        return std::min<int64_t>(MaxBackoffMs, 1000LL << std::min(Attempt++, 4));
    }

    int64_t FNpcifyActorHostSession::RetryDelayMs(int64_t BaseMs) const
    {
        // A release ends the sessions of all pets at once: spread their connects over 1 to 5 s.
        return Options.bCompanion ? std::max(BaseMs, CompanionJitterMs()) : BaseMs;
    }

    int64_t FNpcifyActorHostSession::CompanionJitterMs()
    {
        static thread_local std::mt19937 Random(std::random_device{}());
        return std::uniform_int_distribution<int64_t>(CompanionJitterMinMs, CompanionJitterMaxMs)(Random);
    }

    void FNpcifyActorHostSession::ReportError(const std::string& Code, const FNpcifyMsgPackValue& Details)
    {
        if (OnError) OnError(Code, Details.IsMap() ? Details : FNpcifyMsgPackValue::MakeMap({}));
    }

    void FNpcifyActorHostSession::Finish(ENpcifyActorHostState Final, const std::string& Code, const FNpcifyMsgPackValue& Details)
    {
        bStoppedPending = false;
        const bool bHadSession = HasSession();
        if (!bStopPending)
        {
            SessionId.clear();
        }
        Status = FNpcifyActorStatus();
        Requests.clear();
        bConnectInFlight = bStateInFlight = bControlInFlight = bLinesInFlight = false;
        bFirstStateAccepted = false;
        LastError = Code;
        std::deque<FLine> Ended;
        Ended.swap(Lines);
        for (FLine& Line : Ambient) Ended.push_back(std::move(Line));
        Ambient.clear();
        Answers.clear();
        if (bHadSession && OnReset) OnReset();
        UpdateAnswerWait();
        SetState(Final);
        if (!Code.empty()) ReportError(Code, Details);
        for (const FLine& Line : Ended)
        {
            Result(Line.Perception.EventId, ActorOutcome::Dropped, Code);
        }
    }

    void FNpcifyActorHostSession::SetState(ENpcifyActorHostState Next)
    {
        if (State == Next)
        {
            return;
        }
        State = Next;
        if (State != ENpcifyActorHostState::Paused && State != ENpcifyActorHostState::Running)
        {
            LastReportedKey = ActorHostStateName(State);
            LastReportedState = State;
            if (OnState) OnState(State, Status);
        }
    }

    void FNpcifyActorHostSession::Result(const std::string& EventId, const char* Outcome, const std::string& Detail)
    {
        if (OnPerceptionResult) OnPerceptionResult(EventId, Outcome, Detail);
    }

    void FNpcifyActorHostSession::UpdateAnswerWait()
    {
        const bool bWaiting = IsActive() && HasAwaiting();
        if (bWaiting != bAnswerWait)
        {
            bAnswerWait = bWaiting;
            if (OnAnswerWait) OnAnswerWait(bWaiting);
        }
    }
}
