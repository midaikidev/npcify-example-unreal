#include "Core/NpcifyPlayerSession.h"
#include "Core/NpcifySocketIo.h"

#include <chrono>
#include <utility>

namespace Npcify
{
    namespace
    {
        /** A line without a result ends after this time from its send (the web SDK's line clock). */
        constexpr int64_t LineMs = 120000;
        /** A refused connect and a busy turn end the line after the tries of this time. */
        constexpr int64_t RefusedMs = 25000;
        /** A connect without an acknowledgement goes again after this time. */
        constexpr int64_t ConnectAckMs = 20000;

        int64_t PlayerNowMs()
        {
            using namespace std::chrono;
            return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        }

        /** The delay before try `Attempt` (1 or more): 0.5, 1, 2 and 4 s, then 8 s. */
        int64_t RetryDelayMs(int Attempt)
        {
            static const int64_t Delays[] = {500, 1000, 2000, 4000};
            if (Attempt <= 1) return Delays[0];
            return Attempt <= 4 ? Delays[Attempt - 1] : 8000;
        }

        bool IsRefusedConnect(const std::string& Error)
        {
            return Error == "ACTOR_CAPACITY" || Error == "ACTOR_HOST_EXISTS" || Error == "ACTOR_STAGE_ACTIVE";
        }

        bool IsBusy(int64_t Status, const std::string& Error)
        {
            return Error != "TURN_INTERRUPTED" && (Status == 409 || Status == 502 || Status == 503 || Status == 504);
        }

        /** The code of a refused line (ADR 0018). */
        std::string RefusedLineCode(const std::string& Reason)
        {
            if (Reason == "too_long") return "ACTOR_LINE_TOO_LONG";
            return Reason == "access" ? "ACTOR_ACCESS_DENIED" : "ACTOR_LINE_REFUSED";
        }

        std::string OptionalPlayerString(const std::string& Value)
        {
            return Value.empty() ? "null" : FNpcifySocketIo::JsonString(Value);
        }
    }

    int64_t FNpcifyPlayerSession::NowMs() const
    {
        return Clock ? Clock() : PlayerNowMs();
    }

    void FNpcifyPlayerSession::Send(const std::string& Conversation, const std::string& Key,
        const std::string& Text, const std::string& Parent, const std::string& Memory,
        bool bLiveMotion, FResult Done)
    {
        if (Conversation != ConversationId)
        {
            Clear();
            ConversationId = Conversation;
        }
        const auto Quote = FNpcifySocketIo::JsonString;
        const std::string Content = "{\"kind\":\"line\",\"requestId\":" + Quote(Key) +
            ",\"text\":" + Quote(Text) + ",\"silent\":false,\"incrementalPlayback\":true" +
            ",\"parentStagingId\":" + OptionalPlayerString(Parent) +
            ",\"memoryIdentifier\":" + OptionalPlayerString(Memory) +
            ",\"capabilities\":" + (bLiveMotion ? "[\"motion_frames\"]" : "[]") + "}";
        FLine Line;
        Line.Content = Content;
        Line.Done = std::move(Done);
        Line.Started = NowMs();
        Lines.emplace(Key, std::move(Line));
    }

    void FNpcifyPlayerSession::Clear()
    {
        ConversationId.clear();
        Disconnected();
        FailAll("ACTOR_SESSION_CLOSED");
    }

    void FNpcifyPlayerSession::Refuse(const std::string& Conversation)
    {
        if (Lines.empty() || Conversation != ConversationId) return;
        Disconnected();
        FailAll("ACTOR_ACCESS_DENIED");
    }

    void FNpcifyPlayerSession::Disconnected()
    {
        LoseSession("ACTOR_CONNECTION_FAILED");
        NextConnect = 0;
        RefusedSince = -1;
        ConnectFailures = 0;
    }

    void FNpcifyPlayerSession::Lose(FLine& Line, int64_t Now, const std::string& Failure)
    {
        Line.AckId = -1;
        Line.RetryAt = Now + RetryDelayMs(++Line.Losses);
        Line.Failure = Failure;
    }

    void FNpcifyPlayerSession::LoseSession(const std::string& Failure)
    {
        SessionId.clear();
        ConnectId = -1;
        NextSync = 0;
        Sequence = 0;
        const int64_t Now = NowMs();
        NextConnect = Now + RetryDelayMs(1);
        // A line that waited for its result goes again; the server gives the running or the
        // stored turn with no second charge. A line that waits for its next try keeps its time and
        // takes the loss as its last cause.
        for (auto& Pair : Lines)
        {
            if (Pair.second.AckId >= 0) Lose(Pair.second, Now, Failure);
            else Pair.second.Failure = Failure;
        }
    }

    void FNpcifyPlayerSession::Finish(const std::string& Key, const std::string& Error,
        const std::vector<uint8_t>& Bytes)
    {
        auto It = Lines.find(Key);
        if (It == Lines.end()) return;
        auto Done = std::move(It->second.Done);
        Lines.erase(It);
        if (Done) Done(Bytes, Error);
    }

    void FNpcifyPlayerSession::FailAll(const std::string& Error)
    {
        auto Pending = std::move(Lines);
        Lines.clear();
        for (auto& Pair : Pending)
        {
            if (Pair.second.Done) Pair.second.Done({}, Error);
        }
    }

    void FNpcifyPlayerSession::Tick(FNpcifyConversationSession* Socket)
    {
        if (Lines.empty() && SessionId.empty()) return;
        const int64_t Now = NowMs();
        std::vector<std::pair<std::string, std::string>> Expired;
        for (const auto& Pair : Lines)
        {
            const auto& Line = Pair.second;
            if (Now - Line.Started < LineMs) continue;
            Expired.emplace_back(Pair.first, Line.AckId >= 0 ? "ACTOR_LINE_TIMEOUT" : Line.Failure);
        }
        if (!Expired.empty())
        {
            for (const auto& Line : Expired) Finish(Line.first, Line.second);
            return;
        }
        const bool bReady = Socket && Socket->SendText && Socket->IsJoined(ConversationId);
        if (!bReady) return;
        using Io = FNpcifySocketIo;
        const std::string Conversation = "{\"conversationId\":" + Io::JsonString(ConversationId);
        if (SessionId.empty())
        {
            if (!Lines.empty() && Now >= NextConnect)
            {
                NextConnect = Now + ConnectAckMs;
                ConnectId = Socket->NextAckId++;
                Socket->SendText(Io::Event("actor:connect", Conversation + ",\"player\":true,\"integration\":" +
                    Io::JsonString(Integration) + "}", ConnectId));
            }
            return;
        }

        const std::string Ref = Conversation + ",\"sessionId\":" + Io::JsonString(SessionId);
        if (Now >= NextSync)
        {
            NextSync = Now + 2000;
            Socket->SendText(Io::Event("actor:state_sync", Ref + ",\"sequence\":" + std::to_string(++Sequence) +
                ",\"observedAt\":" + std::to_string(PlayerNowMs()) + ",\"cognitiveLoad\":0,\"activeEntityCount\":1,"
                "\"stagingId\":null,\"lastCommandSequence\":0}"));
        }
        for (auto& Pair : Lines)
        {
            auto& Line = Pair.second;
            if (Line.AckId >= 0 || Line.RetryAt > Now) continue;
            if (Line.Attempts > 0 && OnRetry) OnRetry(Pair.first);
            ++Line.Attempts;
            Line.AckId = Socket->NextAckId++;
            Socket->SendText(Io::Event("actor:perception", Ref + ",\"modality\":\"text\",\"eventId\":" +
                Io::JsonString(Pair.first) + ",\"occurredAt\":" + std::to_string(PlayerNowMs()) +
                ",\"actorId\":\"line:player\",\"actorName\":\"Player\",\"salience\":1,\"ttlMs\":60000,"
                "\"content\":" + Line.Content + "}", Line.AckId));
        }
    }

    bool FNpcifyPlayerSession::Ack(int64_t Id, const std::string& Json)
    {
        using Io = FNpcifySocketIo;
        if (Id < 0) return false;
        const int64_t Now = NowMs();
        if (Id == ConnectId)
        {
            ConnectId = -1;
            NextConnect = 0;
            if (Io::ReadTrue(Json, "ok") && Io::ReadStringField(Json, "conversationId") == ConversationId)
            {
                SessionId = Io::ReadStringField(Json, "sessionId");
            }
            if (!SessionId.empty())
            {
                RefusedSince = -1;
                ConnectFailures = 0;
                return true;
            }
            const std::string Read = Io::ReadStringField(Json, "error");
            const std::string Error = Read.empty() ? "ACTOR_CONNECTION_FAILED" : Read;
            if (Error == "ACTOR_ACCESS_DENIED" || Error == "ACTOR_INVALID_INPUT")
            {
                FailAll(Error);
                return true;
            }
            const int64_t Delay = RetryDelayMs(++ConnectFailures);
            if (IsRefusedConnect(Error))
            {
                if (RefusedSince < 0) RefusedSince = Now;
                if (Now + Delay - RefusedSince > RefusedMs)
                {
                    RefusedSince = -1;
                    ConnectFailures = 0;
                    FailAll(Error);
                    return true;
                }
            }
            NextConnect = Now + Delay;
            for (auto& Pair : Lines) Pair.second.Failure = Error;
            return true;
        }
        for (auto& Pair : Lines)
        {
            if (Pair.second.AckId != Id) continue;
            if (!Io::ReadTrue(Json, "ok"))
            {
                LoseSession("ACTOR_CONNECTION_FAILED");
            }
            else if (!Io::ReadTrue(Json, "accepted"))
            {
                const std::string Reason = Io::ReadStringField(Json, "reason");
                // A session that closed or that another one replaced: the line connects again
                // and goes again with its request ID (ADR 0018).
                if (Reason == "not_current") LoseSession("ACTOR_CONNECTION_FAILED");
                else Finish(Pair.first, RefusedLineCode(Reason));
            }
            return true;
        }
        return false;
    }

    void FNpcifyPlayerSession::Event(const std::string& Name, const std::string& Json,
        const std::vector<uint8_t>& Bytes)
    {
        using Io = FNpcifySocketIo;
        if (Io::ReadStringField(Json, "conversationId") != ConversationId) return;
        if (Name == "actor:error" || (Name == "actor:status" && Io::ReadStringField(Json, "state") == "stopped"))
        {
            if (SessionId.empty() || Io::ReadStringField(Json, "sessionId") != SessionId) return;
            const std::string Code = Io::ReadStringField(Json, "code");
            LoseSession(Code.empty() ? "ACTOR_CONNECTION_FAILED" : Code);
            return;
        }
        if (Name != "actor:line_result") return;
        // A socket gets each request's result once, with the session of its first delivery:
        // after a new connect on the same socket that is the earlier session (ADR 0018). A
        // waiting line takes its result by its request ID.
        const std::string Key = Io::ReadStringField(Json, "requestId");
        if (Io::ReadTrue(Json, "ok") && !Bytes.empty())
        {
            Finish(Key, "", Bytes);
            return;
        }
        const std::string Error = Io::ReadStringField(Json, "message");
        const int64_t Status = Io::ReadNumber(Json, "status", 0);
        auto It = Lines.find(Key);
        if (It == Lines.end()) return;
        auto& Line = It->second;
        if (IsBusy(Status, Error))
        {
            // Another turn of the conversation can hold it: the line tries again for a short time.
            const int64_t Now = NowMs();
            if (Line.BusySince < 0) Line.BusySince = Now;
            if (Now + RetryDelayMs(Line.Losses + 1) - Line.BusySince <= RefusedMs)
            {
                Lose(Line, Now, Error.empty() ? "ACTOR_LINE_FAILED" : Error);
                return;
            }
        }
        Finish(Key, Error.empty() ? "ACTOR_LINE_FAILED" : Error);
    }
}
