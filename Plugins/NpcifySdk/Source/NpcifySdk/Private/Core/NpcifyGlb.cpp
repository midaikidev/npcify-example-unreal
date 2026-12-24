#include "Core/NpcifyGlb.h"

#include "Core/NpcifyJson.h"
#include "Core/NpcifyRotationMath.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Npcify
{
    namespace
    {
        constexpr uint32_t GlbMagic = 0x46546C67;
        constexpr uint32_t JsonChunk = 0x4E4F534A;
        constexpr uint32_t BinaryChunk = 0x004E4942;
        /** More numbers than this in one accessor: not a file that the SDK shows. */
        constexpr int64_t MaxAccessorCount = 64 * 1024 * 1024;

        uint32_t U32(const uint8_t* P)
        {
            return static_cast<uint32_t>(P[0]) | static_cast<uint32_t>(P[1]) << 8 |
                static_cast<uint32_t>(P[2]) << 16 | static_cast<uint32_t>(P[3]) << 24;
        }

        uint32_t BigU16(const uint8_t* P)
        {
            return static_cast<uint32_t>(P[0]) << 8 | P[1];
        }

        int64_t ToInteger(const FNpcifyMsgPackValue* Value, int64_t Default)
        {
            if (!Value || !Value->IsNumber())
            {
                return Default;
            }
            const double Number = Value->AsDouble();
            return std::isfinite(Number) && std::fabs(Number) < 9.0e15 ? static_cast<int64_t>(Number) : Default;
        }

        int ComponentsOf(const std::string& Type)
        {
            if (Type == "SCALAR") return 1;
            if (Type == "VEC2") return 2;
            if (Type == "VEC3") return 3;
            if (Type == "VEC4") return 4;
            if (Type == "MAT4") return 16;
            return 0;
        }

        int BytesOf(int64_t ComponentType)
        {
            switch (ComponentType)
            {
            case 5120:
            case 5121:
                return 1;
            case 5122:
            case 5123:
                return 2;
            case 5125:
            case 5126:
                return 4;
            default:
                return 0;
            }
        }

        float ReadNumber(const uint8_t* P, int64_t ComponentType, bool bNormalized)
        {
            switch (ComponentType)
            {
            case 5120:
            {
                const float V = static_cast<float>(static_cast<int8_t>(P[0]));
                return bNormalized ? std::max(V / 127.0f, -1.0f) : V;
            }
            case 5121:
                return bNormalized ? P[0] / 255.0f : static_cast<float>(P[0]);
            case 5122:
            {
                const float V = static_cast<float>(static_cast<int16_t>(P[0] | P[1] << 8));
                return bNormalized ? std::max(V / 32767.0f, -1.0f) : V;
            }
            case 5123:
            {
                const float V = static_cast<float>(P[0] | P[1] << 8);
                return bNormalized ? V / 65535.0f : V;
            }
            case 5125:
                return static_cast<float>(U32(P));
            default:
            {
                const uint32_t Bits = U32(P);
                float V = 0.0f;
                std::memcpy(&V, &Bits, sizeof(V));
                return std::isfinite(V) ? V : 0.0f;
            }
            }
        }

        double At(const std::vector<FNpcifyMsgPackValue>& Values, size_t Index, double Default)
        {
            return Index < Values.size() ? Values[Index].AsDouble(Default) : Default;
        }

        FNpcifyTransform LocalOf(const FNpcifyMsgPackValue& Node)
        {
            const auto& M = FNpcifyGlb::Array(Node, "matrix");
            if (M.size() == 16)
            {
                const auto Axis = [&M](size_t I) { return FNpcifyVec3(At(M, I, 0), At(M, I + 1, 0), At(M, I + 2, 0)); };
                return {Axis(0), Axis(4), Axis(8), Axis(12)};
            }
            const auto& T = FNpcifyGlb::Array(Node, "translation");
            const auto& R = FNpcifyGlb::Array(Node, "rotation");
            const auto& S = FNpcifyGlb::Array(Node, "scale");
            const FNpcifyQuat Q = FNpcifyQuat(At(R, 0, 0), At(R, 1, 0), At(R, 2, 0), At(R, 3, 1)).Normalized();
            return {
                Q.Rotate({At(S, 0, 1), 0.0, 0.0}),
                Q.Rotate({0.0, At(S, 1, 1), 0.0}),
                Q.Rotate({0.0, 0.0, At(S, 2, 1)}),
                {At(T, 0, 0), At(T, 1, 0), At(T, 2, 0)}};
        }
    }

    int64_t FNpcifyGlb::Integer(const FNpcifyMsgPackValue& Value, const char* Key, int64_t Default)
    {
        return ToInteger(Value.FindField(Key), Default);
    }

    const std::vector<FNpcifyMsgPackValue>& FNpcifyGlb::Array(const FNpcifyMsgPackValue& Value, const char* Key)
    {
        static const std::vector<FNpcifyMsgPackValue> Empty;
        const FNpcifyMsgPackValue* Field = Value.FindField(Key);
        return Field && Field->IsArray() ? Field->ArrayValue : Empty;
    }

    bool FNpcifyGlb::Open(const uint8_t* InData, size_t InSize)
    {
        Binary = nullptr;
        BinarySize = 0;
        if (!InData || InSize < 20 || U32(InData) != GlbMagic || U32(InData + 16) != JsonChunk)
        {
            return false;
        }
        const size_t JsonSize = U32(InData + 12);
        if (JsonSize > InSize - 20)
        {
            return false;
        }
        if (!FNpcifyJson::TryParse(std::string(reinterpret_cast<const char*>(InData) + 20, JsonSize), Root) || !Root.IsMap())
        {
            return false;
        }
        const size_t Next = 20 + JsonSize;
        if (InSize - Next >= 8 && U32(InData + Next + 4) == BinaryChunk)
        {
            Binary = InData + Next + 8;
            BinarySize = std::min<size_t>(U32(InData + Next), InSize - Next - 8);
        }
        ReadNodes();
        return true;
    }

    size_t FNpcifyGlb::Count(const char* Name) const
    {
        return Array(Root, Name).size();
    }

    const FNpcifyMsgPackValue* FNpcifyGlb::Item(const char* Name, int64_t Index) const
    {
        const auto& Items = Array(Root, Name);
        return Index >= 0 && static_cast<size_t>(Index) < Items.size() ? &Items[static_cast<size_t>(Index)] : nullptr;
    }

    void FNpcifyGlb::ReadNodes()
    {
        const auto& Nodes = Array(Root, "nodes");
        const size_t Count = Nodes.size();
        NodeParents.assign(Count, -1);
        NodeWorlds.assign(Count, FNpcifyTransform());
        NodeOrder.clear();
        std::vector<bool> Seen(Count, false);
        std::vector<int> Stack;
        const auto Visit = [&](int64_t First)
        {
            if (First < 0 || static_cast<size_t>(First) >= Count || Seen[static_cast<size_t>(First)])
            {
                return;
            }
            Seen[static_cast<size_t>(First)] = true;
            Stack.push_back(static_cast<int>(First));
            while (!Stack.empty())
            {
                const int Node = Stack.back();
                Stack.pop_back();
                NodeOrder.push_back(Node);
                const FNpcifyTransform Local = LocalOf(Nodes[static_cast<size_t>(Node)]);
                const int Parent = NodeParents[static_cast<size_t>(Node)];
                NodeWorlds[static_cast<size_t>(Node)] =
                    Parent >= 0 ? NodeWorlds[static_cast<size_t>(Parent)] * Local : Local;
                const auto& Children = Array(Nodes[static_cast<size_t>(Node)], "children");
                for (auto It = Children.rbegin(); It != Children.rend(); ++It)
                {
                    const int64_t Child = ToInteger(&*It, -1);
                    // A node has one parent: a second one (a damaged file) is not followed.
                    if (Child >= 0 && static_cast<size_t>(Child) < Count && !Seen[static_cast<size_t>(Child)])
                    {
                        Seen[static_cast<size_t>(Child)] = true;
                        NodeParents[static_cast<size_t>(Child)] = Node;
                        Stack.push_back(static_cast<int>(Child));
                    }
                }
            }
        };
        const FNpcifyMsgPackValue* Scene = Item("scenes", Integer(Root, "scene", 0));
        if (Scene)
        {
            for (const FNpcifyMsgPackValue& Node : Array(*Scene, "nodes"))
            {
                Visit(ToInteger(&Node, -1));
            }
            return;
        }
        std::vector<bool> bChild(Count, false);
        for (const FNpcifyMsgPackValue& Node : Nodes)
        {
            for (const FNpcifyMsgPackValue& Child : Array(Node, "children"))
            {
                const int64_t Index = ToInteger(&Child, -1);
                if (Index >= 0 && static_cast<size_t>(Index) < Count)
                {
                    bChild[static_cast<size_t>(Index)] = true;
                }
            }
        }
        for (size_t I = 0; I < Count; ++I)
        {
            if (!bChild[I])
            {
                Visit(static_cast<int64_t>(I));
            }
        }
    }

    bool FNpcifyGlb::ViewRange(int64_t View, const uint8_t*& Start, size_t& Size, int64_t& Stride) const
    {
        const FNpcifyMsgPackValue* Entry = Item("bufferViews", View);
        if (!Entry || !Binary || Integer(*Entry, "buffer", 0) != 0)
        {
            return false;
        }
        const int64_t Offset = Integer(*Entry, "byteOffset", 0);
        const int64_t Length = Integer(*Entry, "byteLength", -1);
        Stride = Integer(*Entry, "byteStride", 0);
        if (Offset < 0 || Length < 0 || Stride < 0 || Stride > 4096 || static_cast<size_t>(Offset) > BinarySize ||
            static_cast<size_t>(Length) > BinarySize - static_cast<size_t>(Offset))
        {
            return false;
        }
        Start = Binary + Offset;
        Size = static_cast<size_t>(Length);
        return true;
    }

    bool FNpcifyGlb::ReadNumbers(
        int64_t View,
        int64_t Offset,
        int64_t ComponentType,
        bool bNormalized,
        int Components,
        size_t Count,
        std::vector<float>& Out) const
    {
        const uint8_t* Start = nullptr;
        size_t Size = 0;
        int64_t Stride = 0;
        const int Bytes = BytesOf(ComponentType);
        if (Bytes == 0 || Offset < 0 || !ViewRange(View, Start, Size, Stride))
        {
            return false;
        }
        const size_t Entry = static_cast<size_t>(Bytes) * static_cast<size_t>(Components);
        const size_t Step = Stride > 0 ? static_cast<size_t>(Stride) : Entry;
        if (Count == 0 || static_cast<size_t>(Offset) > Size || Entry > Size - static_cast<size_t>(Offset) ||
            (Count - 1) > (Size - static_cast<size_t>(Offset) - Entry) / Step)
        {
            return false;
        }
        Out.resize(Count * static_cast<size_t>(Components));
        const uint8_t* P = Start + Offset;
        for (size_t I = 0; I < Count; ++I, P += Step)
        {
            for (int C = 0; C < Components; ++C)
            {
                Out[I * static_cast<size_t>(Components) + static_cast<size_t>(C)] =
                    ReadNumber(P + C * Bytes, ComponentType, bNormalized);
            }
        }
        return true;
    }

    bool FNpcifyGlb::ReadAccessor(int64_t Index, std::vector<float>& Out, int& Components) const
    {
        const FNpcifyMsgPackValue* Accessor = Item("accessors", Index);
        const FNpcifyMsgPackValue* Type = Accessor ? Accessor->FindField("type") : nullptr;
        Components = Type ? ComponentsOf(Type->AsString()) : 0;
        const int64_t Count = Accessor ? Integer(*Accessor, "count", 0) : 0;
        if (Components == 0 || Count <= 0 || Count > MaxAccessorCount / Components)
        {
            return false;
        }
        const FNpcifyMsgPackValue* Normalized = Accessor->FindField("normalized");
        const bool bNormalized = Normalized && Normalized->AsBool();
        const int64_t ComponentType = Integer(*Accessor, "componentType");
        const int64_t View = Integer(*Accessor, "bufferView");
        const FNpcifyMsgPackValue* Sparse = Accessor->FindField("sparse");
        if (View >= 0)
        {
            if (!ReadNumbers(
                    View, Integer(*Accessor, "byteOffset", 0), ComponentType, bNormalized, Components,
                    static_cast<size_t>(Count), Out))
            {
                return false;
            }
        }
        else
        {
            // Zeros. The file does not have to hold them, so a count alone must not take much memory.
            if (!Sparse || static_cast<size_t>(Count) > std::max<size_t>(BinarySize, 1024))
            {
                return false;
            }
            Out.assign(static_cast<size_t>(Count) * static_cast<size_t>(Components), 0.0f);
        }
        if (!Sparse)
        {
            return true;
        }
        const int64_t Changes = Integer(*Sparse, "count", 0);
        if (Changes == 0)
        {
            return true;
        }
        const FNpcifyMsgPackValue* Places = Sparse->FindField("indices");
        const FNpcifyMsgPackValue* Values = Sparse->FindField("values");
        if (Changes < 0 || Changes > Count || !Places || !Values)
        {
            return false;
        }
        std::vector<float> Index1;
        std::vector<float> Value;
        if (!ReadNumbers(
                Integer(*Places, "bufferView"), Integer(*Places, "byteOffset", 0), Integer(*Places, "componentType"),
                false, 1, static_cast<size_t>(Changes), Index1) ||
            !ReadNumbers(
                Integer(*Values, "bufferView"), Integer(*Values, "byteOffset", 0), ComponentType, bNormalized,
                Components, static_cast<size_t>(Changes), Value))
        {
            return false;
        }
        for (size_t I = 0; I < Index1.size(); ++I)
        {
            const size_t Place = static_cast<size_t>(Index1[I]);
            if (Place >= static_cast<size_t>(Count))
            {
                return false;
            }
            std::copy_n(
                Value.begin() + static_cast<std::ptrdiff_t>(I * static_cast<size_t>(Components)),
                Components,
                Out.begin() + static_cast<std::ptrdiff_t>(Place * static_cast<size_t>(Components)));
        }
        return true;
    }

    bool FNpcifyGlb::IsTree() const
    {
        const auto& Nodes = Array(Root, "nodes");
        std::vector<int64_t> Up(Nodes.size(), -1);
        for (size_t I = 0; I < Nodes.size(); ++I)
        {
            for (const FNpcifyMsgPackValue& Entry : Array(Nodes[I], "children"))
            {
                const int64_t Child = ToInteger(&Entry, -1);
                if (Child < 0 || static_cast<size_t>(Child) >= Nodes.size() || Up[static_cast<size_t>(Child)] >= 0)
                {
                    return false;
                }
                Up[static_cast<size_t>(Child)] = static_cast<int64_t>(I);
            }
        }
        // Each node has one parent: a node that no root reaches is in a circle.
        std::vector<size_t> Waiting;
        for (size_t I = 0; I < Nodes.size(); ++I)
        {
            if (Up[I] < 0)
            {
                Waiting.push_back(I);
            }
        }
        size_t Reached = 0;
        while (!Waiting.empty())
        {
            const size_t Node = Waiting.back();
            Waiting.pop_back();
            ++Reached;
            for (const FNpcifyMsgPackValue& Child : Array(Nodes[Node], "children"))
            {
                Waiting.push_back(static_cast<size_t>(ToInteger(&Child, 0)));
            }
        }
        return Reached == Nodes.size();
    }

    int64_t FNpcifyGlb::CountTriangles() const
    {
        constexpr int64_t Limit = int64_t{1} << 50;
        const auto Entries = [this](int64_t Accessor)
        {
            const FNpcifyMsgPackValue* Found = Item("accessors", Accessor);
            return Found ? std::min(std::max<int64_t>(Integer(*Found, "count", 0), 0), int64_t{1} << 40) : 0;
        };
        std::vector<int64_t> OfMesh;
        for (const FNpcifyMsgPackValue& Mesh : Array(Root, "meshes"))
        {
            int64_t Sum = 0;
            for (const FNpcifyMsgPackValue& Primitive : Array(Mesh, "primitives"))
            {
                const FNpcifyMsgPackValue* Attributes = Primitive.FindField("attributes");
                const int64_t Indices = Integer(Primitive, "indices");
                const int64_t Corners =
                    Entries(Indices >= 0 ? Indices : (Attributes ? Integer(*Attributes, "POSITION") : -1));
                const int64_t Mode = Integer(Primitive, "mode", 4);
                Sum += Mode == 4 ? Corners / 3 : (Mode == 5 || Mode == 6 ? std::max<int64_t>(Corners - 2, 0) : 0);
                Sum = std::min(Sum, Limit);
            }
            OfMesh.push_back(Sum);
        }
        int64_t Total = 0;
        for (const FNpcifyMsgPackValue& Node : Array(Root, "nodes"))
        {
            const int64_t Mesh = Integer(Node, "mesh");
            if (Mesh >= 0 && static_cast<size_t>(Mesh) < OfMesh.size())
            {
                Total = std::min(Total + OfMesh[static_cast<size_t>(Mesh)], Limit);
            }
        }
        return Total;
    }

    bool FNpcifyGlb::ReadImageSize(int64_t Index, FImageSize& Out) const
    {
        const FNpcifyMsgPackValue* Image = Item("images", Index);
        const uint8_t* P = nullptr;
        size_t Size = 0;
        int64_t Stride = 0;
        return Image && ViewRange(Integer(*Image, "bufferView"), P, Size, Stride) && ImageSizeOf(P, Size, Out);
    }

    bool FNpcifyGlb::ImageSizeOf(const uint8_t* P, size_t Size, FImageSize& Out)
    {
        if (!P || Size < 30)
        {
            return false;
        }
        if (std::memcmp(P, "\x89PNG\r\n\x1a\n", 8) == 0)
        {
            Out.Width = static_cast<int64_t>(BigU16(P + 16) << 16 | BigU16(P + 18));
            Out.Height = static_cast<int64_t>(BigU16(P + 20) << 16 | BigU16(P + 22));
            return true;
        }
        if (std::memcmp(P, "RIFF", 4) == 0 && std::memcmp(P + 8, "WEBP", 4) == 0)
        {
            if (std::memcmp(P + 12, "VP8X", 4) == 0)
            {
                Out.Width = 1 + (P[24] | P[25] << 8 | P[26] << 16);
                Out.Height = 1 + (P[27] | P[28] << 8 | P[29] << 16);
                return true;
            }
            if (std::memcmp(P + 12, "VP8L", 4) == 0)
            {
                const uint32_t Bits = U32(P + 21);
                Out.Width = 1 + static_cast<int64_t>(Bits & 0x3FFF);
                Out.Height = 1 + static_cast<int64_t>(Bits >> 14 & 0x3FFF);
                return true;
            }
            if (std::memcmp(P + 12, "VP8 ", 4) == 0)
            {
                Out.Width = (P[26] | P[27] << 8) & 0x3FFF;
                Out.Height = (P[28] | P[29] << 8) & 0x3FFF;
                return true;
            }
            return false;
        }
        if (P[0] != 0xFF || P[1] != 0xD8)
        {
            return false;
        }
        for (size_t At1 = 2; At1 + 9 < Size;)
        {
            if (P[At1] != 0xFF)
            {
                return false;
            }
            const uint8_t Marker = P[At1 + 1];
            if (Marker == 0xFF)
            {
                ++At1;
                continue;
            }
            // The start of a frame holds the size (C4, C8 and CC are other segments).
            if (Marker >= 0xC0 && Marker <= 0xCF && Marker != 0xC4 && Marker != 0xC8 && Marker != 0xCC)
            {
                Out.Height = BigU16(P + At1 + 5);
                Out.Width = BigU16(P + At1 + 7);
                return true;
            }
            At1 += 2 + BigU16(P + At1 + 2);
        }
        return false;
    }
}
