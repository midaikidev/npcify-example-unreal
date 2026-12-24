#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Npcify
{
    /** One file of the model cache (a character's VRM or a VRMA clip). */
    struct FNpcifyModelCacheEntry
    {
        /** The file name stem: a hash of Key that the engine layer makes. */
        std::string Id;
        /** The asset key: see FNpcifyAssetKeys::FromUrl. */
        std::string Key;
        /** "vrm" or "vrma". */
        std::string Kind;
        int64_t Size = 0;
        /** Unix seconds of the last read or write. */
        int64_t LastUsed = 0;
    };

    /**
     * The index of a model cache directory, without file IO: the engine layer reads and
     * writes the files. A slot is a character's model as the game asks for it (server,
     * character, variant, asset profile); it points to the entry that the server gave last,
     * for a start without network.
     */
    class FNpcifyModelCacheIndex
    {
    public:
        static constexpr int FormatVersion = 1;

        /** An ID of the encryption key of the files ("" = files are not encrypted). */
        std::string KeyId;
        std::map<std::string, FNpcifyModelCacheEntry> Entries;
        std::map<std::string, std::string> Slots;

        std::string ToJson() const;
        /** False when the text is not an index of this format: the caller starts an empty index. */
        static bool FromJson(const std::string& Json, FNpcifyModelCacheIndex& Out);

        int64_t TotalBytes() const;
        const FNpcifyModelCacheEntry* Find(const std::string& Id) const;
        void Put(const FNpcifyModelCacheEntry& Entry);
        void Touch(const std::string& Id, int64_t Now);
        /** Removes the entry and the slots that point to it. */
        void Remove(const std::string& Id);
        /**
         * Sets the slot to the entry. Returns the entry that the slot pointed to before when no
         * other slot points to it (a model that the server replaced), else "".
         */
        std::string SetSlot(const std::string& Slot, const std::string& Id);
        std::string SlotEntry(const std::string& Slot) const;

        /**
         * The entries to delete, least recently used first, so that the total is at most
         * MaxBytes. Pinned entries (in use) are never in the result. MaxBytes <= 0 = no limit.
         */
        std::vector<std::string> PickEvictions(int64_t MaxBytes, const std::set<std::string>& Pinned) const;
    };

    /** Keys and slots of downloaded character assets. */
    class FNpcifyAssetKeys
    {
    public:
        /**
         * The key of an address: scheme, host, port, path and query, without the fragment. A signed
         * storage URL has no query in its key: its path is the storage object key, which the server
         * changes when the owner changes the model. "" when the URL is not http(s).
         */
        static std::string FromUrl(const std::string& Url);
        static std::string HostOf(const std::string& Url);
        static std::string Slot(
            const std::string& BaseUrl,
            const std::string& CharacterId,
            const std::string& VariantKey,
            const std::string& AssetProfile
        );
        /** True when the key is a server copy of a source file (`asset-variants/`). */
        static bool IsServerCopy(const std::string& Key);
        static bool IsGzip(const uint8_t* Data, size_t Size);
        static bool IsGlb(const uint8_t* Data, size_t Size);
    };

    /** Where an asset request failed. */
    enum class ENpcifyAssetStep
    {
        Info,
        ModelUrl,
        VariantUrl,
        AnimationUrl,
        Storage
    };

    /** Stable error codes of the model loader. */
    class FNpcifyAssetErrors
    {
    public:
        /**
         * The code of a failed request: a server code of a 401 or 403 (for example
         * HOSTED_DISABLED, SERVER_RENDERING_PROTECTED, NATIVE_SESSION_INVALID) as it is, else
         * UNAUTHORIZED, FORBIDDEN, NOT_FOUND, MODEL_MISSING, VARIANT_NOT_FOUND,
         * ANIMATION_NOT_FOUND, NETWORK or REQUEST_REFUSED.
         */
        static std::string CodeFor(
            ENpcifyAssetStep Step,
            int StatusCode,
            const std::string& Body,
            const std::string& TransportError
        );
        /** True for codes that can change without a change on the server (a retry or offline start can help). */
        static bool IsTransient(const std::string& Code);
    };
}
