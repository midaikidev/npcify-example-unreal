#include "Core/NpcifyActorWire.h"

#include "Core/NpcifyJson.h"
#include "Core/NpcifySocketIo.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <utility>

namespace Npcify
{
    namespace
    {
        constexpr int MaxContentDepth = 8;

        std::string Quote(const std::string& Value)
        {
            return FNpcifySocketIo::JsonString(Value);
        }

        std::string Reference(const std::string& ConversationId, const std::string& SessionId)
        {
            return "\"conversationId\":" + Quote(ConversationId) + ",\"sessionId\":" + Quote(SessionId);
        }

        std::string Number(double Value)
        {
            if (!std::isfinite(Value))
            {
                throw std::invalid_argument("A JSON number must be finite.");
            }
            if (std::trunc(Value) == Value && std::fabs(Value) < 9007199254740992.0)
            {
                return std::to_string(static_cast<int64_t>(Value));
            }
            char Buffer[40];
            std::snprintf(Buffer, sizeof(Buffer), "%.17g", Value);
            return Buffer;
        }

        double Clamp01(double Value)
        {
            if (!std::isfinite(Value) || Value < 0.0) return 0.0;
            return Value > 1.0 ? 1.0 : Value;
        }

        std::string Trim(const std::string& Value)
        {
            const size_t First = Value.find_first_not_of(" \t\r\n");
            if (First == std::string::npos) return std::string();
            const size_t Last = Value.find_last_not_of(" \t\r\n");
            return Value.substr(First, Last - First + 1);
        }

        size_t Depth(const FNpcifyMsgPackValue& Value)
        {
            size_t Deepest = 0;
            if (Value.IsArray())
            {
                for (const auto& Item : Value.ArrayValue) Deepest = std::max(Deepest, Depth(Item));
                return Deepest + 1;
            }
            if (Value.IsMap())
            {
                for (const auto& Pair : Value.MapValue) Deepest = std::max(Deepest, Depth(Pair.second));
                return Deepest + 1;
            }
            return 0;
        }

        std::string PerceptionFields(const FNpcifyActorPerception& Event)
        {
            std::string Out = "\"eventId\":" + Quote(Event.EventId) +
                ",\"modality\":" + Quote(Event.Modality) +
                ",\"actorId\":" + Quote(Event.ActorId) +
                ",\"actorName\":" + Quote(Event.ActorName) +
                ",\"salience\":" + Number(Clamp01(Event.Salience)) +
                ",\"content\":" + (Event.Content.IsString()
                    ? Quote(Trim(Event.Content.StringValue))
                    : FNpcifyActorWire::ToJson(Event.Content)) +
                ",\"occurredAt\":" + std::to_string(Event.OccurredAt);
            if (!Event.DedupeKey.empty())
            {
                Out += ",\"dedupeKey\":" + Quote(Event.DedupeKey);
            }
            if (Event.TtlMs > 0)
            {
                Out += ",\"ttlMs\":" + std::to_string(Event.TtlMs);
            }
            if (Event.bPrincipal)
            {
                Out += ",\"principal\":true";
            }
            return Out;
        }

        // Socket.IO sends each Buffer as an attachment and leaves {_placeholder: true, num: N}.
        FNpcifyMsgPackValue Fill(const FNpcifyMsgPackValue& Value, const std::vector<std::vector<uint8_t>>& Attachments)
        {
            if (Value.IsArray())
            {
                std::vector<FNpcifyMsgPackValue> Items;
                Items.reserve(Value.ArrayValue.size());
                for (const auto& Item : Value.ArrayValue) Items.push_back(Fill(Item, Attachments));
                return FNpcifyMsgPackValue::MakeArray(std::move(Items));
            }
            if (!Value.IsMap())
            {
                return Value;
            }
            const FNpcifyMsgPackValue* Placeholder = Value.FindField("_placeholder");
            const FNpcifyMsgPackValue* Num = Value.FindField("num");
            if (Placeholder && Placeholder->AsBool() && Num && Num->IsInt() && Value.MapValue.size() == 2)
            {
                if (Num->IntValue < 0 || static_cast<size_t>(Num->IntValue) >= Attachments.size())
                {
                    throw std::runtime_error("An actor event names an attachment that did not arrive.");
                }
                return FNpcifyMsgPackValue::MakeBinary(Attachments[static_cast<size_t>(Num->IntValue)]);
            }
            std::map<std::string, FNpcifyMsgPackValue> Fields;
            for (const auto& Pair : Value.MapValue) Fields.emplace(Pair.first, Fill(Pair.second, Attachments));
            // The NPCP decoder gives base64 audio as bytes: the JSON form gets the same shape.
            auto Type = Fields.find("type");
            auto Data = Fields.find("data");
            if (Type != Fields.end() && Type->second.IsString() && Data != Fields.end() && Data->second.IsString() &&
                (Type->second.StringValue == "base64" || Type->second.StringValue == "speech_chunk"))
            {
                Data->second = FNpcifyMsgPackValue::MakeBinary(FNpcifyProtocol::DecodeBase64(Data->second.StringValue));
                if (Type->second.StringValue == "base64") Type->second = FNpcifyMsgPackValue::MakeString("bytes");
            }
            return FNpcifyMsgPackValue::MakeMap(std::move(Fields));
        }

        std::string StringField(const FNpcifyMsgPackValue& Value, const char* Key)
        {
            const FNpcifyMsgPackValue* Field = Value.FindField(Key);
            return Field && Field->IsString() ? Field->StringValue : std::string();
        }

        int64_t IntField(const FNpcifyMsgPackValue& Value, const char* Key, int64_t Fallback = 0)
        {
            const FNpcifyMsgPackValue* Field = Value.FindField(Key);
            return Field && Field->IsNumber() ? Field->AsInt64(Fallback) : Fallback;
        }
    }

    std::string FNpcifyActorCommand::StreamEventType() const
    {
        const FNpcifyMsgPackValue* EventType = Event.IsMap() ? Event.FindField("type") : nullptr;
        return EventType && EventType->IsString() ? EventType->StringValue : std::string();
    }

    std::string FNpcifyActorWire::ToJson(const FNpcifyMsgPackValue& Value)
    {
        switch (Value.Type)
        {
        case ENpcifyMsgPackType::Null: return "null";
        case ENpcifyMsgPackType::Bool: return Value.BoolValue ? "true" : "false";
        case ENpcifyMsgPackType::Int: return std::to_string(Value.IntValue);
        case ENpcifyMsgPackType::Float: return Number(Value.FloatValue);
        case ENpcifyMsgPackType::String: return Quote(Value.StringValue);
        case ENpcifyMsgPackType::Array:
        {
            std::string Out = "[";
            for (size_t Index = 0; Index < Value.ArrayValue.size(); ++Index)
            {
                if (Index > 0) Out += ",";
                Out += ToJson(Value.ArrayValue[Index]);
            }
            return Out + "]";
        }
        case ENpcifyMsgPackType::Map:
        {
            std::string Out = "{";
            bool bFirst = true;
            for (const auto& Pair : Value.MapValue)
            {
                if (!bFirst) Out += ",";
                bFirst = false;
                Out += Quote(Pair.first) + ":" + ToJson(Pair.second);
            }
            return Out + "}";
        }
        default:
            throw std::invalid_argument("Binary data has no JSON form.");
        }
    }

    bool FNpcifyActorWire::IsValidIntentName(const std::string& Name)
    {
        if (Name.empty() || Name.size() > 40 || Name[0] < 'a' || Name[0] > 'z') return false;
        for (const char C : Name)
        {
            if (!((C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '_')) return false;
        }
        return true;
    }

    std::string FNpcifyActorWire::ValidateConnect(const FNpcifyActorConnectOptions& Options)
    {
        if (Trim(Options.ConversationId).empty()) return "The conversation ID is empty.";
        if (Options.Intents.size() > MaxIntents) return "A host can declare at most 16 intents.";
        for (size_t Index = 0; Index < Options.Intents.size(); ++Index)
        {
            const FNpcifyActorIntentDefinition& Intent = Options.Intents[Index];
            if (!IsValidIntentName(Intent.Name)) return "The intent name \"" + Intent.Name + "\" is not valid.";
            if (Trim(Intent.Description).empty() || Intent.Description.size() > MaxIntentDescription)
                return "The description of the intent \"" + Intent.Name + "\" must have 1 to 500 characters.";
            for (size_t Other = 0; Other < Index; ++Other)
            {
                if (Options.Intents[Other].Name == Intent.Name) return "The intent name \"" + Intent.Name + "\" occurs two times.";
            }
        }
        if (!Options.IntentTiming.empty() && Options.IntentTiming != "after_staging" && Options.IntentTiming != "early")
            return "The intent timing must be after_staging or early.";
        if (Options.IdleTickMs != -1 && Options.IdleTickMs != 0 &&
            (Options.IdleTickMs < MinIdleTickMs || Options.IdleTickMs > MaxIdleTickMs))
            return "The idle interval must be 15 to 600 seconds.";
        if (Options.Capabilities.size() > 8) return "A host can declare at most 8 capabilities.";
        if (!Options.TimeZone.empty() && !Options.bCompanion) return "Only a companion host sends a time zone.";
        if (Options.bSilent && !Options.bCompanion) return "Only a companion host sends silent.";
        if (Options.TimeZone.size() > 64) return "The time zone has more than 64 characters.";
        if (Options.bCompanion && !Options.RenderSessionId.empty()) return "A companion host has no render session.";
        return std::string();
    }

    std::string FNpcifyActorWire::ValidatePerception(const FNpcifyActorPerception& Event)
    {
        if (Event.Modality != "text" && Event.Modality != "voice" && Event.Modality != "spatial" && Event.Modality != "action_event")
            return "The modality must be text, voice, spatial or action_event.";
        if (Event.EventId.empty() || Event.EventId.size() > MaxIdLength) return "The event ID must have 1 to 128 characters.";
        if (Trim(Event.ActorId).empty() || Event.ActorId.size() > MaxIdLength) return "The actor ID must have 1 to 128 characters.";
        if (Trim(Event.ActorName).empty() || Event.ActorName.size() > MaxNameLength) return "The actor name must have 1 to 256 characters.";
        if (Event.DedupeKey.size() > MaxIdLength) return "The dedupe key has more than 128 characters.";
        if (!std::isfinite(Event.Salience) || Event.Salience < 0.0 || Event.Salience > 1.0) return "The salience must be from 0 to 1.";
        if (Event.TtlMs < 0 || Event.TtlMs > 60000) return "The time to live must be from 1 to 60,000 ms.";
        if (Event.Content.IsString())
        {
            const std::string Text = Trim(Event.Content.StringValue);
            if (Text.empty()) return "The content is empty.";
            if (Quote(Text).size() > MaxContentLength) return "The content has more than 8,192 characters.";
            return std::string();
        }
        if (!Event.Content.IsMap()) return "The content must be a text or a dictionary.";
        if (Depth(Event.Content) > MaxContentDepth) return "The content has more than eight nested levels.";
        try
        {
            if (ToJson(Event.Content).size() > MaxContentLength) return "The content has more than 8,192 characters.";
        }
        catch (const std::exception&)
        {
            return "The content must have JSON values only.";
        }
        return std::string();
    }

    std::string FNpcifyActorWire::Connect(const FNpcifyActorConnectOptions& Options)
    {
        std::string Out = "{\"conversationId\":" + Quote(Trim(Options.ConversationId));
        if (Options.bHostControl) Out += ",\"hostControl\":true";
        if (!Options.Capabilities.empty())
        {
            Out += ",\"capabilities\":[";
            for (size_t Index = 0; Index < Options.Capabilities.size(); ++Index)
            {
                Out += (Index > 0 ? "," : "") + Quote(Options.Capabilities[Index]);
            }
            Out += "]";
        }
        if (!Options.Intents.empty())
        {
            Out += ",\"intents\":[";
            for (size_t Index = 0; Index < Options.Intents.size(); ++Index)
            {
                Out += std::string(Index > 0 ? "," : "") + "{\"name\":" + Quote(Options.Intents[Index].Name) +
                    ",\"description\":" + Quote(Trim(Options.Intents[Index].Description)) + "}";
            }
            Out += "]";
        }
        if (!Options.IntentTiming.empty()) Out += ",\"intentTiming\":" + Quote(Options.IntentTiming);
        if (Options.IdleTickMs >= 0) Out += ",\"idleTickMs\":" + std::to_string(Options.IdleTickMs);
        if (!Options.RenderSessionId.empty()) Out += ",\"renderSessionId\":" + Quote(Options.RenderSessionId);
        if (Options.bCompanion)
        {
            Out += ",\"companion\":true";
            if (!Options.TimeZone.empty()) Out += ",\"timeZone\":" + Quote(Options.TimeZone);
            // The server starts each session with voice: a companion sends its mute at each connect.
            Out += std::string(",\"silent\":") + (Options.bSilent ? "true" : "false");
        }
        return Out + "}";
    }

    std::string FNpcifyActorWire::StateSync(const std::string& ConversationId, const std::string& SessionId,
        const FNpcifyActorStateReport& Report)
    {
        std::string Out = "{" + Reference(ConversationId, SessionId) +
            ",\"sequence\":" + std::to_string(Report.Sequence) +
            ",\"observedAt\":" + std::to_string(Report.ObservedAt) +
            ",\"cognitiveLoad\":" + Number(Clamp01(Report.CognitiveLoad)) +
            ",\"stagingId\":" + (Report.StagingId.empty() ? std::string("null") : Quote(Report.StagingId)) +
            ",\"activeEntityCount\":" + std::to_string(Report.ActiveEntityCount < 0 ? 0 : Report.ActiveEntityCount) +
            ",\"lastCommandSequence\":" + std::to_string(Report.LastCommandSequence);
        const std::string Situation = Trim(Report.Situation);
        if (!Situation.empty())
        {
            Out += ",\"situation\":" + Quote(Situation.substr(0, MaxSituationLength));
        }
        if (Report.Silent >= 0)
        {
            Out += std::string(",\"silent\":") + (Report.Silent > 0 ? "true" : "false");
        }
        return Out + "}";
    }

    std::string FNpcifyActorWire::Perception(const std::string& ConversationId, const std::string& SessionId,
        const FNpcifyActorPerception& Event)
    {
        return "{" + Reference(ConversationId, SessionId) + "," + PerceptionFields(Event) + "}";
    }

    std::string FNpcifyActorWire::Perceptions(const std::string& ConversationId, const std::string& SessionId,
        const std::vector<FNpcifyActorPerception>& Events)
    {
        std::string Out = "{" + Reference(ConversationId, SessionId) + ",\"events\":[";
        for (size_t Index = 0; Index < Events.size(); ++Index)
        {
            Out += std::string(Index > 0 ? "," : "") + "{" + PerceptionFields(Events[Index]) + "}";
        }
        return Out + "]}";
    }

    std::string FNpcifyActorWire::Control(const std::string& ConversationId, const std::string& SessionId, const std::string& Action)
    {
        return "{" + Reference(ConversationId, SessionId) + ",\"action\":" + Quote(Action) + "}";
    }

    std::string FNpcifyActorWire::IntentResult(const std::string& ConversationId, const std::string& SessionId,
        const std::string& IntentId, const std::string& Status, const std::string& Summary, bool bQuiet)
    {
        std::string Out = "{" + Reference(ConversationId, SessionId) + ",\"intentId\":" + Quote(IntentId) +
            ",\"status\":" + Quote(Status);
        const std::string Text = Trim(Summary);
        if (!Text.empty()) Out += ",\"summary\":" + Quote(Text.substr(0, MaxSummaryLength));
        if (bQuiet) Out += ",\"quiet\":true";
        return Out + "}";
    }

    FNpcifyMsgPackValue FNpcifyActorWire::ReadArgument(const std::string& PacketJson, const std::vector<std::vector<uint8_t>>& Attachments)
    {
        const FNpcifyMsgPackValue Array = FNpcifyJson::Parse(PacketJson);
        if (!Array.IsArray() || Array.ArrayValue.empty())
        {
            throw std::runtime_error("An actor packet has no argument.");
        }
        // An event packet starts with its name; an acknowledgement has its data first.
        const size_t Index = Array.ArrayValue[0].IsString() && Array.ArrayValue.size() > 1 ? 1 : 0;
        return Fill(Array.ArrayValue[Index], Attachments);
    }

    bool FNpcifyActorWire::ParseCommand(const FNpcifyMsgPackValue& Argument, FNpcifyActorCommand& Out)
    {
        if (!Argument.IsMap())
        {
            return false;
        }
        Out = FNpcifyActorCommand();
        Out.ProtocolVersion = IntField(Argument, "protocolVersion");
        Out.ConversationId = StringField(Argument, "conversationId");
        Out.SessionId = StringField(Argument, "sessionId");
        Out.Sequence = IntField(Argument, "sequence", -1);
        const std::string Type = StringField(Argument, "type");
        if (Type == "staging")
        {
            const FNpcifyMsgPackValue* Frame = Argument.FindField("frame");
            if (!Frame || !Frame->IsBinary()) return false;
            Out.Type = ENpcifyActorCommandType::Staging;
            Out.Frame = Frame->BinaryValue;
        }
        else if (Type == "stream")
        {
            const FNpcifyMsgPackValue* Event = Argument.FindField("event");
            if (!Event || !Event->IsMap()) return false;
            Out.Type = ENpcifyActorCommandType::Stream;
            Out.Event = *Event;
            Out.StagingId = StringField(*Event, "stagingId");
        }
        else if (Type == "reaction")
        {
            Out.Type = ENpcifyActorCommandType::Reaction;
            Out.Reaction = StringField(Argument, "reaction");
            Out.TargetActorId = StringField(Argument, "targetActorId");
            Out.EventId = StringField(Argument, "eventId");
            const FNpcifyMsgPackValue* Duration = Argument.FindField("durationMs");
            Out.DurationMs = Duration && Duration->IsNumber() ? Duration->AsDouble() : 0.0;
        }
        else if (Type == "lifecycle")
        {
            Out.Type = ENpcifyActorCommandType::Lifecycle;
            Out.Action = StringField(Argument, "action");
            if (Out.Action != "pause" && Out.Action != "resume" && Out.Action != "interrupt" && Out.Action != "stop") return false;
        }
        else if (Type == "intent")
        {
            Out.Type = ENpcifyActorCommandType::Intent;
            Out.IntentId = StringField(Argument, "intentId");
            Out.Name = StringField(Argument, "name");
            Out.Input = StringField(Argument, "input");
            Out.StagingId = StringField(Argument, "stagingId");
            if (Out.IntentId.empty()) return false;
        }
        else
        {
            return false;
        }
        return !Out.ConversationId.empty() && !Out.SessionId.empty() && Out.Sequence > 0;
    }

    FNpcifyActorStatus FNpcifyActorWire::ParseStatus(const FNpcifyMsgPackValue& Value)
    {
        FNpcifyActorStatus Status;
        if (!Value.IsMap()) return Status;
        Status.ConversationId = StringField(Value, "conversationId");
        Status.SessionId = StringField(Value, "sessionId");
        Status.State = StringField(Value, "state");
        const FNpcifyMsgPackValue* Generating = Value.FindField("generating");
        Status.bGenerating = Generating && Generating->AsBool();
        Status.QueueSize = IntField(Value, "queueSize");
        const FNpcifyMsgPackValue* Load = Value.FindField("cognitiveLoad");
        Status.CognitiveLoad = Load && Load->IsNumber() ? Load->AsDouble() : 0.0;
        Status.StagingId = StringField(Value, "stagingId");
        Status.ActiveEntityCount = IntField(Value, "activeEntityCount");
        Status.LastCommandSequence = IntField(Value, "lastCommandSequence");
        const FNpcifyMsgPackValue* Whisper = Value.FindField("hasPendingWhisper");
        Status.bHasPendingWhisper = Whisper && Whisper->AsBool();
        Status.OpenIntentCount = IntField(Value, "openIntentCount");
        Status.bValid = !Status.SessionId.empty() && !Status.ConversationId.empty() && !Status.State.empty();
        Status.Raw = Value;
        return Status;
    }

    FNpcifyActorReceipt FNpcifyActorWire::ParseReceipt(const FNpcifyMsgPackValue& Value)
    {
        FNpcifyActorReceipt Receipt;
        if (!Value.IsMap()) return Receipt;
        const FNpcifyMsgPackValue* Accepted = Value.FindField("accepted");
        Receipt.bAccepted = Accepted && Accepted->AsBool();
        Receipt.Reason = StringField(Value, "reason");
        return Receipt;
    }

    std::string FNpcifyActorWire::LineText(const FNpcifyActorPerception& Event)
    {
        return Event.Content.IsString() ? Trim(Event.Content.StringValue) : std::string();
    }

    std::string FNpcifyActorWire::MakeEventId()
    {
        static thread_local std::mt19937_64 Random(std::random_device{}() ^
            (static_cast<uint64_t>(std::random_device{}()) << 32));
        const uint64_t High = (Random() & 0xffffffffffff0fffULL) | 0x0000000000004000ULL;
        const uint64_t Low = (Random() & 0x3fffffffffffffffULL) | 0x8000000000000000ULL;
        char Buffer[40];
        std::snprintf(Buffer, sizeof(Buffer), "%08x-%04x-%04x-%04x-%012llx",
            static_cast<unsigned>(High >> 32), static_cast<unsigned>((High >> 16) & 0xffff),
            static_cast<unsigned>(High & 0xffff), static_cast<unsigned>(Low >> 48),
            static_cast<unsigned long long>(Low & 0xffffffffffffULL));
        return Buffer;
    }
}
