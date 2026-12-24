#pragma once

#include "Core/NpcifyProtocol.h"

#include <cstdint>
#include <string>
#include <vector>

// The messages of an environment host of the Actor Protocol (docs/actor-protocol.md): the JSON
// that the host sends and the events that it receives. Engine-independent C++17.
namespace Npcify
{
    /** An action that the host does for the character (ADR 0014). */
    struct FNpcifyActorIntentDefinition
    {
        std::string Name;
        std::string Description;
    };

    /** The fields of `actor:connect` for a host session (ADR 0015). */
    struct FNpcifyActorConnectOptions
    {
        std::string ConversationId;
        bool bHostControl = true;
        /** What the host plays, for example `motion_frames`. */
        std::vector<std::string> Capabilities;
        std::vector<FNpcifyActorIntentDefinition> Intents;
        /** Empty, `after_staging` or `early`. */
        std::string IntentTiming;
        /** -1: not sent (the server default). 0: no idle turns. Else 15,000 to 600,000. */
        int64_t IdleTickMs = -1;
        std::string RenderSessionId;
        /**
         * A companion host: the host of a signed-in user (a desktop companion, ADR 0020). Never
         * with an API key. Takes TimeZone; refuses RenderSessionId.
         */
        bool bCompanion = false;
        /** IANA time zone of the person (only with bCompanion), for example Asia/Tokyo. */
        std::string TimeZone;
        /** Only with bCompanion (sent as `silent`): the server makes the turns without speech. */
        bool bSilent = false;
    };

    /** One observation of the host. */
    struct FNpcifyActorPerception
    {
        std::string EventId;
        /** `text`, `voice`, `spatial` or `action_event`. */
        std::string Modality = "text";
        std::string ActorId;
        std::string ActorName;
        double Salience = 0.5;
        /** A nonempty string or a map. */
        FNpcifyMsgPackValue Content;
        int64_t OccurredAt = 0;
        std::string DedupeKey;
        /** 0: not sent (the server default). Else 1 to 60,000. */
        int64_t TtlMs = 0;
        /** The person for whom the host works (ADR 0014). */
        bool bPrincipal = false;
    };

    /** One `actor:state_sync`. */
    struct FNpcifyActorStateReport
    {
        int64_t Sequence = 0;
        int64_t ObservedAt = 0;
        double CognitiveLoad = 0.0;
        std::string StagingId;
        int64_t ActiveEntityCount = 1;
        int64_t LastCommandSequence = 0;
        std::string Situation;
        /** -1: not sent (no change). 0 or 1: `silent` of a companion, from the next turn. */
        int Silent = -1;
    };

    /** `actor:status` and the data of the connect and control acknowledgements. */
    struct FNpcifyActorStatus
    {
        bool bValid = false;
        std::string ConversationId;
        std::string SessionId;
        /** `paused`, `running` or `stopped`. */
        std::string State;
        bool bGenerating = false;
        int64_t QueueSize = 0;
        double CognitiveLoad = 0.0;
        std::string StagingId;
        int64_t ActiveEntityCount = 0;
        int64_t LastCommandSequence = 0;
        bool bHasPendingWhisper = false;
        int64_t OpenIntentCount = 0;
        /** The whole status object of the server, with fields that this SDK does not know. */
        FNpcifyMsgPackValue Raw;
    };

    enum class ENpcifyActorCommandType : uint8_t
    {
        Unknown,
        Staging,
        Stream,
        Reaction,
        Lifecycle,
        Intent,
    };

    /** One `actor:command`. */
    struct FNpcifyActorCommand
    {
        ENpcifyActorCommandType Type = ENpcifyActorCommandType::Unknown;
        int64_t ProtocolVersion = 0;
        std::string ConversationId;
        std::string SessionId;
        int64_t Sequence = 0;
        /** Staging: the binary NPCP `staging` frame. */
        std::vector<uint8_t> Frame;
        /** Stream: one live staging event, in the form of a decoded `conversations:stream` event. */
        FNpcifyMsgPackValue Event;
        /** Reaction: `acknowledge` or `orient`. */
        std::string Reaction;
        std::string TargetActorId;
        std::string EventId;
        double DurationMs = 0.0;
        /** Lifecycle: `pause`, `resume`, `interrupt` or `stop`. */
        std::string Action;
        /** Intent. */
        std::string IntentId;
        std::string Name;
        std::string Input;
        /** Intent: the staging of the request. Stream: the staging of the event. */
        std::string StagingId;

        /** The `type` field of a stream event, or an empty string. */
        std::string StreamEventType() const;
    };

    /** One receipt of `actor:perception` or of an item of `actor:perceptions`. */
    struct FNpcifyActorReceipt
    {
        bool bAccepted = false;
        std::string Reason;
    };

    class FNpcifyActorWire
    {
    public:
        static constexpr int64_t ProtocolVersion = 1;
        static constexpr size_t MaxIntents = 16;
        static constexpr size_t MaxIntentDescription = 500;
        static constexpr size_t MaxBatch = 64;
        static constexpr size_t MaxIdLength = 128;
        static constexpr size_t MaxNameLength = 256;
        static constexpr size_t MaxContentLength = 8192;
        static constexpr size_t MaxSituationLength = 4000;
        static constexpr size_t MaxSummaryLength = 2000;
        static constexpr int64_t MinIdleTickMs = 15000;
        static constexpr int64_t MaxIdleTickMs = 600000;

        /** A JSON text of a value without binary data. Throws std::invalid_argument for binary data or a value that is not finite. */
        static std::string ToJson(const FNpcifyMsgPackValue& Value);

        /** An empty string when the options are valid; else the reason. */
        static std::string ValidateConnect(const FNpcifyActorConnectOptions& Options);
        /** An empty string when the perception is valid; else the reason. */
        static std::string ValidatePerception(const FNpcifyActorPerception& Perception);
        static bool IsValidIntentName(const std::string& Name);

        static std::string Connect(const FNpcifyActorConnectOptions& Options);
        static std::string StateSync(const std::string& ConversationId, const std::string& SessionId, const FNpcifyActorStateReport& Report);
        static std::string Perception(const std::string& ConversationId, const std::string& SessionId, const FNpcifyActorPerception& Perception);
        static std::string Perceptions(const std::string& ConversationId, const std::string& SessionId, const std::vector<FNpcifyActorPerception>& Perceptions);
        static std::string Control(const std::string& ConversationId, const std::string& SessionId, const std::string& Action);
        static std::string IntentResult(const std::string& ConversationId, const std::string& SessionId,
            const std::string& IntentId, const std::string& Status, const std::string& Summary, bool bQuiet);

        /**
         * The first argument of an event or an acknowledgement (the JSON array of a Socket.IO
         * packet), with each binary placeholder replaced by its attachment. Throws
         * std::runtime_error for invalid JSON or a placeholder without its attachment.
         */
        static FNpcifyMsgPackValue ReadArgument(const std::string& PacketJson, const std::vector<std::vector<uint8_t>>& Attachments = {});
        static bool ParseCommand(const FNpcifyMsgPackValue& Argument, FNpcifyActorCommand& Out);
        static FNpcifyActorStatus ParseStatus(const FNpcifyMsgPackValue& Value);
        static FNpcifyActorReceipt ParseReceipt(const FNpcifyMsgPackValue& Value);

        /** A random UUID (version 4) for an event ID. */
        static std::string MakeEventId();
        /** The text that the server gets for a perception with string content (trimmed); else empty. */
        static std::string LineText(const FNpcifyActorPerception& Event);
    };
}
