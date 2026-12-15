#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace Npcify
{
    class FNpcifyConversationSession;

    /**
     * One API-key player per conversation socket. A waiting line outlives a lost session or
     * socket (ADR 0018): it connects again and goes again with its request ID, and the server
     * gives the running or the stored turn. The line ends with its result, a refusal, or the
     * time bounds of the web SDK's line clock (120 s from the send; 25 s for a refused connect or
     * a busy turn).
     */
    class FNpcifyPlayerSession
    {
    public:
        explicit FNpcifyPlayerSession(const char* InIntegration) : Integration(InIntegration) {}

        using FResult = std::function<void(const std::vector<uint8_t>& Bytes, const std::string& Error)>;
        void Send(const std::string& Conversation, const std::string& Key, const std::string& Text,
            const std::string& Parent, const std::string& Memory, bool bLiveMotion, FResult Done);
        void Tick(FNpcifyConversationSession* Socket);
        std::function<void(const std::string&)> OnRetry;
        /** Milliseconds for the time bounds; empty uses the system clock (tests set it). */
        std::function<int64_t()> Clock;
        void Refuse(const std::string& Conversation);
        /** The socket or the session is lost: the waiting lines connect again. */
        void Disconnected();
        /** The player leaves the conversation: each waiting line ends with `ACTOR_SESSION_CLOSED`. */
        void Clear();
        bool Ack(int64_t Id, const std::string& Json);
        void Event(const std::string& Name, const std::string& Json, const std::vector<uint8_t>& Bytes = {});

    private:
        struct FLine
        {
            std::string Content;
            FResult Done;
            int64_t AckId = -1;
            int64_t Started = 0;
            int64_t RetryAt = 0;
            int64_t BusySince = -1;
            int Attempts = 0;
            int Losses = 0;
            /** The error of the line when its time ends without a result. */
            std::string Failure = "ACTOR_CONNECTION_FAILED";
        };

        int64_t NowMs() const;
        void Lose(FLine& Line, int64_t Now, const std::string& Failure);
        void LoseSession(const std::string& Failure);
        void Finish(const std::string& Key, const std::string& Error, const std::vector<uint8_t>& Bytes = {});
        void FailAll(const std::string& Error);
        std::string Integration;
        std::string ConversationId;
        std::string SessionId;
        int64_t ConnectId = -1;
        int64_t NextConnect = 0;
        int64_t NextSync = 0;
        int64_t Sequence = 0;
        int64_t RefusedSince = -1;
        int ConnectFailures = 0;
        std::map<std::string, FLine> Lines;
    };
}
