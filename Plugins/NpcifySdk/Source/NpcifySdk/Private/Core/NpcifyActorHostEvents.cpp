#include "Core/NpcifyActorHost.h"

#include "Core/NpcifySocketIo.h"

#include <algorithm>
#include <exception>
#include <utility>

// The answers and the events of the server for an actor host session (NpcifyActorHost.cpp holds
// its lifecycle and what it sends).
namespace Npcify
{
    namespace
    {
        bool IsRefusalToRetry(const std::string& Code)
        {
            return Code == "ACTOR_HOST_EXISTS" || Code == "ACTOR_PLAYER_ACTIVE" || Code == "ACTOR_STAGE_ACTIVE" ||
                Code == "ACTOR_CAPACITY";
        }

        bool IsFinalRefusal(const std::string& Code)
        {
            return Code == "ACTOR_ACCESS_DENIED" || Code == "ACTOR_OPENING_REQUIRED" || Code == "ACTOR_INVALID_INPUT" ||
                Code == "CONVERSATION_ACCESS_DENIED" || Code == "ACTOR_NOT_FOUND" || Code == "ACCESS_LOST" ||
                Code.rfind("NATIVE_SESSION", 0) == 0;
        }

        std::string StagingIdOfFrame(const std::vector<uint8_t>& Frame)
        {
            try
            {
                const FNpcifyMsgPackValue Payload = FNpcifyProtocol::DecodeNpcp(Frame, ENpcifyPerformanceKind::Staging);
                const FNpcifyMsgPackValue* Id = Payload.FindField("stagingId");
                return Id && Id->IsString() ? Id->StringValue : std::string();
            }
            catch (const std::exception&)
            {
                return std::string();
            }
        }
    }

    bool FNpcifyActorHostSession::Ack(int64_t Id, const std::string& Json)
    {
        auto It = Requests.find(Id);
        if (It == Requests.end())
        {
            return false;
        }
        const FRequest Request = It->second;
        Requests.erase(It);
        FNpcifyMsgPackValue Answer;
        try
        {
            Answer = FNpcifyActorWire::ReadArgument(Json);
        }
        catch (const std::exception&)
        {
            Answer = FNpcifyMsgPackValue();
        }
        const FNpcifyMsgPackValue* Ok = Answer.IsMap() ? Answer.FindField("ok") : nullptr;
        const bool bOk = Ok && Ok->AsBool();
        const FNpcifyMsgPackValue* Data = Answer.IsMap() ? Answer.FindField("data") : nullptr;
        const FNpcifyMsgPackValue Empty;
        const FNpcifyMsgPackValue& Body = Data ? *Data : Empty;
        const FNpcifyMsgPackValue* ErrorField = Answer.IsMap() ? Answer.FindField("error") : nullptr;
        const std::string Error = ErrorField && ErrorField->IsString() ? ErrorField->StringValue : std::string();

        if (Request.Kind == ERequest::Connect)
        {
            bConnectInFlight = false;
            if (IsActive()) OnConnectAck(bOk, Body, Error, Answer);
            return true;
        }
        if (Request.SessionId != SessionId || !IsActive())
        {
            // An answer of an older session.
            if (Request.Kind == ERequest::Perceptions && Request.Detail != "ambient") bLinesInFlight = false;
            return true;
        }
        switch (Request.Kind)
        {
        case ERequest::State:
        {
            bStateInFlight = false;
            const FNpcifyMsgPackValue* Accepted = Body.IsMap() ? Body.FindField("accepted") : nullptr;
            if (bOk && Accepted && Accepted->AsBool())
            {
                bFirstStateAccepted = true;
                RefusedStates = 0;
                if (Request.Detail == "silent:0" || Request.Detail == "silent:1") ServerSilent = Request.Detail == "silent:1" ? 1 : 0;
            }
            else
            {
                ++RefusedStates;
                if (OnLog) OnLog("The server refused a state report.");
            }
            if (RefusedStates >= RefusedStatesBeforeError && !bStateRefusalReported)
            {
                // A device clock far from the server's makes every state stale.
                bStateRefusalReported = true;
                ReportError(ActorHostCodes::StateRefused);
            }
            break;
        }
        case ERequest::Control:
            bControlInFlight = false;
            if (bOk)
            {
                ApplyStatus(FNpcifyActorWire::ParseStatus(Body));
                if (Request.Detail == "interrupt" || Request.Detail == "pause")
                {
                    // The turn that ran was consumed; a line that waits for its turn gets no answer.
                    if (Status.QueueSize == 0) FinishAwaiting(ActorOutcome::Interrupted, Request.Detail);
                }
            }
            else
            {
                ReportError(Error.empty() ? std::string(ActorHostCodes::ConnectionFailed) : Error, Answer);
            }
            break;
        case ERequest::IntentResult:
        {
            const FNpcifyMsgPackValue* Accepted = Body.IsMap() ? Body.FindField("accepted") : nullptr;
            if (!bOk || !Accepted || !Accepted->AsBool())
            {
                ReportError(ActorHostCodes::IntentResultRefused, Answer);
            }
            break;
        }
        case ERequest::Perceptions:
            OnPerceptionsAck(Request, bOk, Body, Error);
            break;
        default:
            break;
        }
        return true;
    }

    void FNpcifyActorHostSession::OnConnectAck(bool bOk, const FNpcifyMsgPackValue& Data, const std::string& Error,
        const FNpcifyMsgPackValue& Answer)
    {
        const FNpcifyActorStatus Next = bOk ? FNpcifyActorWire::ParseStatus(Data) : FNpcifyActorStatus();
        if (bOk && Next.bValid && Next.ConversationId == FNpcifySocketIo::TrimId(Options.ConversationId))
        {
            SessionId = Next.SessionId;
            ServerSilent = bConnectSilent ? 1 : 0;
            Attempt = 0;
            RefusalSince = 0;
            bFirstStateAccepted = false;
            bStateRefusalReported = false;
            RefusedStates = 0;
            LastCommandSequence = 0;
            StateSequence = 0;
            NextStateAt = 0;
            if (OnReset) OnReset();
            ApplyStatus(Next);
            return;
        }
        const std::string Code = Error.empty() ? std::string(ActorHostCodes::ConnectionFailed) : Error;
        if (Code == "ACTOR_INVALID_INPUT" && Options.IdleTickMs == 0)
        {
            // This server does not know "no idle turns": it must not charge them in silence.
            Finish(ENpcifyActorHostState::Stopped, ActorHostCodes::IdleOffUnsupported, Answer);
            return;
        }
        if (IsFinalRefusal(Code))
        {
            Finish(ENpcifyActorHostState::Stopped, Code, Answer);
            return;
        }
        if (Code == "ACTOR_SERVER_DRAINING")
        {
            NextConnectAt = NowMs + RetryDelayMs(DrainingRetryMs);
            return;
        }
        if (Code == "ACTOR_REQUEST_FAILED")
        {
            // A storage error of the server: not a refusal, so no time limit. Retry with back-off.
            NextConnectAt = NowMs + RetryDelayMs(NextBackoffMs());
            return;
        }
        if (RefusalSince == 0)
        {
            RefusalSince = NowMs;
        }
        if (NowMs - RefusalSince >= RefusalWindowMs)
        {
            Finish(ENpcifyActorHostState::Stopped, Code, Answer);
            return;
        }
        NextConnectAt = NowMs + RetryDelayMs(IsRefusalToRetry(Code) ? RefusalRetryMs : NextBackoffMs());
    }

    void FNpcifyActorHostSession::OnPerceptionsAck(const FRequest& Request, bool bOk, const FNpcifyMsgPackValue& Data,
        const std::string& Error)
    {
        const bool bLines = Request.Detail != "ambient";
        if (bLines) bLinesInFlight = false;
        const FNpcifyMsgPackValue* Receipts = Data.IsMap() ? Data.FindField("receipts") : nullptr;
        for (size_t Index = 0; Index < Request.EventIds.size(); ++Index)
        {
            const std::string& Id = Request.EventIds[Index];
            FNpcifyActorReceipt Receipt;
            if (bOk && Receipts && Receipts->IsArray() && Index < Receipts->ArrayValue.size())
            {
                Receipt = FNpcifyActorWire::ParseReceipt(Receipts->ArrayValue[Index]);
            }
            else
            {
                Receipt.Reason = Error.empty() ? std::string("invalid") : Error;
            }
            // A line that goes again after a lost answer can be a duplicate of itself.
            const bool bAccepted = Receipt.bAccepted || (bLines && Receipt.Reason == "duplicate");
            if (!bLines)
            {
                Result(Id, bAccepted ? ActorOutcome::Accepted : ActorOutcome::Refused, Receipt.Reason);
                continue;
            }
            auto Line = std::find_if(Lines.begin(), Lines.end(), [&](const FLine& Item) {
                return Item.Perception.EventId == Id;
            });
            if (Line == Lines.end())
            {
                continue;
            }
            if (bAccepted)
            {
                Line->Stage = ELineStage::Awaiting;
                Line->AwaitSince = NowMs;
                Result(Id, ActorOutcome::Accepted);
            }
            else if (Receipt.Reason == "capacity")
            {
                // The server queue is full: the line waits for the next idle moment.
                Line->Stage = ELineStage::Held;
            }
            else
            {
                Lines.erase(Line);
                Result(Id, Receipt.Reason == "expired" ? ActorOutcome::Expired : ActorOutcome::Refused, Receipt.Reason);
            }
        }
        UpdateAnswerWait();
    }

    void FNpcifyActorHostSession::Event(const std::string& Name, const std::string& Json,
        const std::vector<std::vector<uint8_t>>& Attachments)
    {
        if (!IsActive() || (!HasSession() && LostSessionId.empty()))
        {
            return;
        }
        FNpcifyMsgPackValue Argument;
        try
        {
            Argument = FNpcifyActorWire::ReadArgument(Json, Attachments);
        }
        catch (const std::exception&)
        {
            return;
        }
        if (!Argument.IsMap())
        {
            return;
        }
        const FNpcifyMsgPackValue* Conversation = Argument.FindField("conversationId");
        const FNpcifyMsgPackValue* Session = Argument.FindField("sessionId");
        if (!Conversation || !Conversation->IsString() || !Session || !Session->IsString() ||
            Conversation->StringValue != FNpcifySocketIo::TrimId(Options.ConversationId))
        {
            return;
        }
        if (Session->StringValue != SessionId || !HasSession())
        {
            // The server closes a session with its `stopped` status first, then its error code.
            if (Name == "actor:error" && !LostSessionId.empty() && Session->StringValue == LostSessionId)
            {
                const FNpcifyMsgPackValue* LostCode = Argument.FindField("code");
                const std::string Code = LostCode && LostCode->IsString() ? LostCode->StringValue : std::string();
                if (OnLog) OnLog("The ended session " + LostSessionId + " reported " + Code + ".");
                if (Code == "ACCESS_LOST" || Code == "REPLACED" || Code == "EVICTED")
                {
                    Finish(ENpcifyActorHostState::Stopped, Code, Argument);
                    return;
                }
                if (Code == "SERVER_DRAINING" && !bConnectInFlight)
                {
                    NextConnectAt = std::max(NextConnectAt, NowMs + RetryDelayMs(DrainingRetryMs));
                }
                ReportError(Code, Argument);
            }
            return;
        }
        if (Name == "actor:command")
        {
            const FNpcifyMsgPackValue* SequenceField = Argument.FindField("sequence");
            const int64_t Sequence = SequenceField ? SequenceField->AsInt64(-1) : -1;
            if (Sequence <= LastCommandSequence)
            {
                return;
            }
            FNpcifyActorCommand Command;
            if (FNpcifyActorWire::ParseCommand(Argument, Command) && Command.ProtocolVersion == FNpcifyActorWire::ProtocolVersion)
            {
                HandleCommand(Command);
                return;
            }
            // A command that this SDK cannot play still counts as received: after an interrupt the
            // server refuses each state that does not acknowledge the last command.
            LastCommandSequence = Sequence;
            bSyncSoon = true;
            if (OnLog) OnLog("A command that this SDK does not know was skipped (sequence " + std::to_string(Sequence) + ").");
            return;
        }
        if (Name == "actor:status")
        {
            const FNpcifyActorStatus Next = FNpcifyActorWire::ParseStatus(Argument);
            if (!Next.bValid)
            {
                return;
            }
            if (Next.State == "stopped")
            {
                // The server ended the session. Its code (REPLACED, HOST_TIMEOUT, ...) comes next:
                // the next tick decides between a reconnect and the end of the host.
                bStoppedPending = true;
                return;
            }
            ApplyStatus(Next);
            return;
        }
        if (Name == "actor:error")
        {
            const FNpcifyMsgPackValue* CodeField = Argument.FindField("code");
            const std::string Code = CodeField && CodeField->IsString() ? CodeField->StringValue : std::string();
            if (Code == "ACCESS_LOST" || Code == "REPLACED" || Code == "EVICTED")
            {
                // REPLACED, EVICTED: another host (another pet of the same login, the web chat) took
                // the conversation. No reconnect loop against it; the game connects on a user action.
                Finish(ENpcifyActorHostState::Stopped, Code, Argument);
                return;
            }
            if (Code == "INSUFFICIENT_POINTS" || Code == "OWNER_INSUFFICIENT_POINTS")
            {
                // The server pauses the loop after a refused price: the host does not resume it
                // by itself. The game resumes after a top-up.
                bWantRunning = false;
            }
            // The whole payload: the client shows the web chat's dialog for its code and data.
            ReportError(Code, Argument);
            if (Code == "INSUFFICIENT_POINTS" || Code == "OWNER_INSUFFICIENT_POINTS")
            {
                // The game sends the refused lines again after a top-up: the host does not.
                FinishRefusedTurn(ActorOutcome::Failed, Code, Argument);
            }
            else if (Code == "CONTENT_REFUSED")
            {
                // The model refused the turn: it is consumed, and the loop goes on.
                FinishRefusedTurn(ActorOutcome::Refused, Code, Argument);
            }
            else if (Code == "TURN_FAILED")
            {
                FinishAwaiting(ActorOutcome::Failed, Code);
            }
            else if (Code == "HOST_TIMEOUT" || Code == "LEASE_LOST" || Code == "SERVER_DRAINING")
            {
                LoseSession(Code == "SERVER_DRAINING" ? DrainingRetryMs : 0, Code);
            }
        }
    }

    void FNpcifyActorHostSession::HandleCommand(const FNpcifyActorCommand& Command)
    {
        LastCommandSequence = Command.Sequence;
        if (Command.Type == ENpcifyActorCommandType::Intent)
        {
            if (OnIntent) OnIntent(Command);
            bSyncSoon = true;
            return;
        }
        const std::string EventType = Command.StreamEventType();
        // The playback starts first, so that the end of the wait finds the turn that plays.
        if (OnCommand) OnCommand(Command);
        if (Command.Type == ENpcifyActorCommandType::Stream && EventType == "start")
        {
            AnswerLines(Command.StagingId);
        }
        else if (Command.Type == ENpcifyActorCommandType::Staging && HasAwaiting())
        {
            AnswerLines(StagingIdOfFrame(Command.Frame));
        }
        // Audio and motion data change no host state: the heartbeat acknowledges them.
        if (!(Command.Type == ENpcifyActorCommandType::Stream &&
            (EventType == "speech_chunk" || EventType == "speech_complete" || EventType == "motion_frames")))
        {
            bSyncSoon = true;
        }
    }

    void FNpcifyActorHostSession::AnswerLines(const std::string& StagingId)
    {
        std::vector<std::string> Answered;
        for (auto It = Lines.begin(); It != Lines.end();)
        {
            if (It->Stage != ELineStage::Awaiting)
            {
                ++It;
                continue;
            }
            Answered.push_back(It->Perception.EventId);
            It = Lines.erase(It);
        }
        for (const std::string& Id : Answered)
        {
            Result(Id, ActorOutcome::Answered, StagingId);
        }
        UpdateAnswerWait();
    }

    void FNpcifyActorHostSession::FinishAwaiting(const char* Outcome, const std::string& Detail)
    {
        std::vector<std::string> Ended;
        for (auto It = Lines.begin(); It != Lines.end();)
        {
            if (It->Stage != ELineStage::Awaiting)
            {
                ++It;
                continue;
            }
            Ended.push_back(It->Perception.EventId);
            It = Lines.erase(It);
        }
        for (const std::string& Id : Ended)
        {
            Result(Id, Outcome, Detail);
        }
        UpdateAnswerWait();
    }

    void FNpcifyActorHostSession::FinishRefusedTurn(const char* Outcome, const std::string& Code,
        const FNpcifyMsgPackValue& Argument)
    {
        const FNpcifyMsgPackValue* Refused = Argument.FindField("lines");
        if (!Refused || !Refused->IsArray())
        {
            FinishAwaiting(Outcome, Code);
            return;
        }
        std::vector<std::string> Texts;
        for (const FNpcifyMsgPackValue& Text : Refused->ArrayValue)
        {
            if (Text.IsString()) Texts.push_back(Text.StringValue);
        }
        std::vector<std::string> Ended;
        for (auto It = Lines.begin(); It != Lines.end();)
        {
            auto Match = It->Stage == ELineStage::Awaiting
                ? std::find(Texts.begin(), Texts.end(), FNpcifyActorWire::LineText(It->Perception))
                : Texts.end();
            if (Match == Texts.end())
            {
                ++It;
                continue;
            }
            // One text ends one line: two equal lines in one turn come twice.
            Texts.erase(Match);
            Ended.push_back(It->Perception.EventId);
            It = Lines.erase(It);
        }
        for (const std::string& Id : Ended)
        {
            Result(Id, Outcome, Code);
        }
        UpdateAnswerWait();
    }

    void FNpcifyActorHostSession::ApplyStatus(const FNpcifyActorStatus& Next)
    {
        if (!Next.bValid || Next.SessionId != SessionId)
        {
            return;
        }
        Status = Next;
        if (Status.State == "running") SetState(ENpcifyActorHostState::Running);
        else if (Status.State == "paused") SetState(ENpcifyActorHostState::Paused);
        const std::string Key = std::string(ActorHostStateName(State)) + "|" + (Status.bGenerating ? "1" : "0") + "|" +
            std::to_string(Status.QueueSize) + "|" + std::to_string(Status.OpenIntentCount);
        if (Key != LastReportedKey)
        {
            LastReportedKey = Key;
            LastReportedState = State;
            if (OnState) OnState(State, Status);
        }
    }
}
