#include "Core/NpcifyModelCache.h"

#include "Core/NpcifyJson.h"
#include "Core/NpcifyProtocol.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace Npcify
{
    namespace
    {
        void AppendJsonString(std::string& Out, const std::string& Value)
        {
            Out += '"';
            for (const char Raw : Value)
            {
                const unsigned char C = static_cast<unsigned char>(Raw);
                switch (C)
                {
                    case '"': Out += "\\\""; break;
                    case '\\': Out += "\\\\"; break;
                    case '\n': Out += "\\n"; break;
                    case '\r': Out += "\\r"; break;
                    case '\t': Out += "\\t"; break;
                    default:
                        if (C < 0x20)
                        {
                            char Buffer[8];
                            std::snprintf(Buffer, sizeof(Buffer), "\\u%04x", C);
                            Out += Buffer;
                        }
                        else
                        {
                            Out += Raw;
                        }
                }
            }
            Out += '"';
        }

        std::string LowerCase(std::string Value)
        {
            std::transform(Value.begin(), Value.end(), Value.begin(), [](unsigned char C) {
                return static_cast<char>(std::tolower(C));
            });
            return Value;
        }

        /** A server error code: upper case letters, digits and underscores, at least 3 characters. */
        bool IsServerCode(const std::string& Value)
        {
            if (Value.size() < 3 || Value.size() > 64 || !std::isupper(static_cast<unsigned char>(Value[0])))
            {
                return false;
            }
            for (const char C : Value)
            {
                if (!(std::isupper(static_cast<unsigned char>(C)) || std::isdigit(static_cast<unsigned char>(C)) || C == '_'))
                {
                    return false;
                }
            }
            return true;
        }

        std::string ReadBodyField(const std::string& Body, const char* Field)
        {
            FNpcifyMsgPackValue Parsed;
            if (Body.empty() || !FNpcifyJson::TryParse(Body, Parsed) || !Parsed.IsMap())
            {
                return "";
            }
            const FNpcifyMsgPackValue* Value = Parsed.FindField(Field);
            return Value && Value->IsString() ? Value->StringValue : "";
        }

        bool BodySays(const std::string& Body, const char* Text)
        {
            return LowerCase(ReadBodyField(Body, "message")) == LowerCase(Text);
        }
    }

    std::string FNpcifyModelCacheIndex::ToJson() const
    {
        std::string Out = "{\"version\":" + std::to_string(FormatVersion) + ",\"keyId\":";
        AppendJsonString(Out, KeyId);
        Out += ",\"entries\":[";
        bool bFirst = true;
        for (const auto& Pair : Entries)
        {
            const FNpcifyModelCacheEntry& E = Pair.second;
            if (!bFirst) Out += ',';
            bFirst = false;
            Out += "{\"id\":";
            AppendJsonString(Out, E.Id);
            Out += ",\"key\":";
            AppendJsonString(Out, E.Key);
            Out += ",\"kind\":";
            AppendJsonString(Out, E.Kind);
            Out += ",\"size\":" + std::to_string(E.Size);
            Out += ",\"lastUsed\":" + std::to_string(E.LastUsed) + "}";
        }
        Out += "],\"slots\":{";
        bFirst = true;
        for (const auto& Pair : Slots)
        {
            if (!bFirst) Out += ',';
            bFirst = false;
            AppendJsonString(Out, Pair.first);
            Out += ':';
            AppendJsonString(Out, Pair.second);
        }
        Out += "}}";
        return Out;
    }

    bool FNpcifyModelCacheIndex::FromJson(const std::string& Json, FNpcifyModelCacheIndex& Out)
    {
        FNpcifyMsgPackValue Root;
        if (!FNpcifyJson::TryParse(Json, Root) || !Root.IsMap())
        {
            return false;
        }
        const FNpcifyMsgPackValue* Version = Root.FindField("version");
        if (!Version || Version->AsInt64(-1) != FormatVersion)
        {
            return false;
        }
        FNpcifyModelCacheIndex Result;
        if (const FNpcifyMsgPackValue* KeyId = Root.FindField("keyId"))
        {
            Result.KeyId = KeyId->AsString();
        }
        if (const FNpcifyMsgPackValue* List = Root.FindField("entries"))
        {
            if (!List->IsArray()) return false;
            for (const FNpcifyMsgPackValue& Item : List->ArrayValue)
            {
                if (!Item.IsMap()) return false;
                FNpcifyModelCacheEntry E;
                const FNpcifyMsgPackValue* Id = Item.FindField("id");
                const FNpcifyMsgPackValue* Key = Item.FindField("key");
                const FNpcifyMsgPackValue* Kind = Item.FindField("kind");
                const FNpcifyMsgPackValue* Size = Item.FindField("size");
                const FNpcifyMsgPackValue* Used = Item.FindField("lastUsed");
                if (!Id || !Id->IsString() || Id->StringValue.empty() || !Key || !Key->IsString() ||
                    !Kind || !Kind->IsString() || !Size || !Size->IsNumber())
                {
                    return false;
                }
                E.Id = Id->StringValue;
                E.Key = Key->StringValue;
                E.Kind = Kind->StringValue;
                E.Size = Size->AsInt64();
                E.LastUsed = Used ? Used->AsInt64() : 0;
                Result.Entries[E.Id] = E;
            }
        }
        if (const FNpcifyMsgPackValue* Slots = Root.FindField("slots"))
        {
            if (!Slots->IsMap()) return false;
            for (const auto& Pair : Slots->MapValue)
            {
                if (Pair.second.IsString() && Result.Entries.count(Pair.second.StringValue) != 0)
                {
                    Result.Slots[Pair.first] = Pair.second.StringValue;
                }
            }
        }
        Out = std::move(Result);
        return true;
    }

    int64_t FNpcifyModelCacheIndex::TotalBytes() const
    {
        int64_t Total = 0;
        for (const auto& Pair : Entries)
        {
            Total += Pair.second.Size;
        }
        return Total;
    }

    const FNpcifyModelCacheEntry* FNpcifyModelCacheIndex::Find(const std::string& Id) const
    {
        const auto It = Entries.find(Id);
        return It == Entries.end() ? nullptr : &It->second;
    }

    void FNpcifyModelCacheIndex::Put(const FNpcifyModelCacheEntry& Entry)
    {
        Entries[Entry.Id] = Entry;
    }

    void FNpcifyModelCacheIndex::Touch(const std::string& Id, int64_t Now)
    {
        const auto It = Entries.find(Id);
        if (It != Entries.end())
        {
            It->second.LastUsed = std::max(It->second.LastUsed, Now);
        }
    }

    void FNpcifyModelCacheIndex::Remove(const std::string& Id)
    {
        Entries.erase(Id);
        for (auto It = Slots.begin(); It != Slots.end();)
        {
            if (It->second == Id)
            {
                It = Slots.erase(It);
            }
            else
            {
                ++It;
            }
        }
    }

    std::string FNpcifyModelCacheIndex::SetSlot(const std::string& Slot, const std::string& Id)
    {
        std::string Previous;
        const auto It = Slots.find(Slot);
        if (It != Slots.end())
        {
            Previous = It->second;
        }
        Slots[Slot] = Id;
        if (Previous.empty() || Previous == Id)
        {
            return "";
        }
        for (const auto& Pair : Slots)
        {
            if (Pair.second == Previous)
            {
                return "";
            }
        }
        return Previous;
    }

    std::string FNpcifyModelCacheIndex::SlotEntry(const std::string& Slot) const
    {
        const auto It = Slots.find(Slot);
        return It == Slots.end() ? "" : It->second;
    }

    std::vector<std::string> FNpcifyModelCacheIndex::PickEvictions(
        int64_t MaxBytes,
        const std::set<std::string>& Pinned
    ) const
    {
        std::vector<std::string> Result;
        if (MaxBytes <= 0)
        {
            return Result;
        }
        int64_t Total = TotalBytes();
        if (Total <= MaxBytes)
        {
            return Result;
        }
        std::vector<const FNpcifyModelCacheEntry*> Order;
        for (const auto& Pair : Entries)
        {
            if (Pinned.count(Pair.first) == 0)
            {
                Order.push_back(&Pair.second);
            }
        }
        std::sort(Order.begin(), Order.end(), [](const FNpcifyModelCacheEntry* A, const FNpcifyModelCacheEntry* B) {
            return A->LastUsed != B->LastUsed ? A->LastUsed < B->LastUsed : A->Id < B->Id;
        });
        for (const FNpcifyModelCacheEntry* E : Order)
        {
            if (Total <= MaxBytes)
            {
                break;
            }
            Result.push_back(E->Id);
            Total -= E->Size;
        }
        return Result;
    }

    /** True for the query of a signed URL of S3, Google Cloud Storage, CloudFront or Azure Blob Storage. */
    static bool IsSignature(const std::string& Query)
    {
        const std::string Text = LowerCase(Query);
        const auto Has = [&Text](const std::string& Name) {
            return Text.find("?" + Name + "=") != std::string::npos || Text.find("&" + Name + "=") != std::string::npos;
        };
        return Has("x-amz-signature") || Has("x-goog-signature") || (Has("sig") && Has("sv")) ||
            (Has("signature") && (Has("awsaccesskeyid") || Has("googleaccessid") || Has("key-pair-id")));
    }

    std::string FNpcifyAssetKeys::FromUrl(const std::string& Url)
    {
        const size_t SchemeEnd = Url.find("://");
        if (SchemeEnd == std::string::npos)
        {
            return "";
        }
        const std::string Scheme = LowerCase(Url.substr(0, SchemeEnd));
        if (Scheme != "http" && Scheme != "https")
        {
            return "";
        }
        const size_t AuthorityStart = SchemeEnd + 3;
        size_t End = Url.find_first_of("?#", AuthorityStart);
        if (End == std::string::npos)
        {
            End = Url.size();
        }
        const size_t PathStart = Url.find('/', AuthorityStart);
        std::string Authority;
        std::string Path;
        if (PathStart == std::string::npos || PathStart > End)
        {
            Authority = Url.substr(AuthorityStart, End - AuthorityStart);
            Path = "/";
        }
        else
        {
            Authority = Url.substr(AuthorityStart, PathStart - AuthorityStart);
            Path = Url.substr(PathStart, End - PathStart);
        }
        const size_t At = Authority.rfind('@');
        if (At != std::string::npos)
        {
            Authority = Authority.substr(At + 1);
        }
        Authority = LowerCase(Authority);
        if (Authority.empty())
        {
            return "";
        }
        // The default port is the same server as no port.
        const std::string DefaultPort = Scheme == "https" ? ":443" : ":80";
        if (Authority.size() > DefaultPort.size() &&
            Authority.compare(Authority.size() - DefaultPort.size(), DefaultPort.size(), DefaultPort) == 0)
        {
            Authority.resize(Authority.size() - DefaultPort.size());
        }
        // Another query can be another file. The query of a signed storage URL is only its signature.
        std::string Query;
        if (End < Url.size() && Url[End] == '?')
        {
            Query = Url.substr(End, Url.find('#', End) - End);
        }
        return Scheme + "://" + Authority + Path + (Query.size() < 2 || IsSignature(Query) ? std::string() : Query);
    }

    std::string FNpcifyAssetKeys::HostOf(const std::string& Url)
    {
        const std::string Key = FromUrl(Url);
        if (Key.empty())
        {
            return "";
        }
        const size_t Start = Key.find("://") + 3;
        const size_t Slash = Key.find('/', Start);
        return Key.substr(Start, Slash == std::string::npos ? std::string::npos : Slash - Start);
    }

    std::string FNpcifyAssetKeys::Slot(
        const std::string& BaseUrl,
        const std::string& CharacterId,
        const std::string& VariantKey,
        const std::string& AssetProfile
    )
    {
        const std::string Variant = VariantKey.empty() ? std::string(FNpcifyProtocol::DefaultVariantKey) : VariantKey;
        return HostOf(BaseUrl) + "|" + CharacterId + "|" + Variant + "|" + AssetProfile;
    }

    bool FNpcifyAssetKeys::IsServerCopy(const std::string& Key)
    {
        return Key.find("/asset-variants/") != std::string::npos;
    }

    bool FNpcifyAssetKeys::IsGzip(const uint8_t* Data, size_t Size)
    {
        return Data != nullptr && Size >= 2 && Data[0] == 0x1f && Data[1] == 0x8b;
    }

    bool FNpcifyAssetKeys::IsGlb(const uint8_t* Data, size_t Size)
    {
        return Data != nullptr && Size >= 12 && Data[0] == 'g' && Data[1] == 'l' && Data[2] == 'T' && Data[3] == 'F';
    }

    std::string FNpcifyAssetErrors::CodeFor(
        ENpcifyAssetStep Step,
        int StatusCode,
        const std::string& Body,
        const std::string& TransportError
    )
    {
        if (!TransportError.empty() || StatusCode <= 0)
        {
            return "NETWORK";
        }
        if (StatusCode == 401 || StatusCode == 403)
        {
            const std::string Code = ReadBodyField(Body, "code");
            if (IsServerCode(Code))
            {
                return Code;
            }
            const std::string Message = ReadBodyField(Body, "message");
            if (IsServerCode(Message))
            {
                return Message;
            }
            return StatusCode == 401 ? "UNAUTHORIZED" : "FORBIDDEN";
        }
        if (StatusCode == 404 || StatusCode == 410)
        {
            switch (Step)
            {
                case ENpcifyAssetStep::Info:
                    return "NOT_FOUND";
                case ENpcifyAssetStep::AnimationUrl:
                    return "ANIMATION_NOT_FOUND";
                case ENpcifyAssetStep::Storage:
                    return "MODEL_MISSING";
                case ENpcifyAssetStep::VariantUrl:
                    if (BodySays(Body, "Variant not found"))
                    {
                        return "VARIANT_NOT_FOUND";
                    }
                    break;
                case ENpcifyAssetStep::ModelUrl:
                    break;
            }
            if (BodySays(Body, "Avatar asset not found") || StatusCode == 410)
            {
                return "MODEL_MISSING";
            }
            return "NOT_FOUND";
        }
        if (StatusCode == 408 || StatusCode == 429 || StatusCode >= 500)
        {
            return "NETWORK";
        }
        return "REQUEST_REFUSED";
    }

    bool FNpcifyAssetErrors::IsTransient(const std::string& Code)
    {
        return Code == "NETWORK";
    }
}
