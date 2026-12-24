#pragma once

#include "Core/NpcifyLiveMotion.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Npcify
{
    /** A 4 x 4 transform of glTF: three axes and an origin. */
    struct FNpcifyTransform
    {
        FNpcifyVec3 X{1.0, 0.0, 0.0};
        FNpcifyVec3 Y{0.0, 1.0, 0.0};
        FNpcifyVec3 Z{0.0, 0.0, 1.0};
        FNpcifyVec3 Origin;

        FNpcifyVec3 Direction(const FNpcifyVec3& V) const { return X * V.X + Y * V.Y + Z * V.Z; }
        FNpcifyVec3 Point(const FNpcifyVec3& V) const { return Direction(V) + Origin; }
        FNpcifyTransform operator*(const FNpcifyTransform& Other) const
        {
            return {Direction(Other.X), Direction(Other.Y), Direction(Other.Z), Point(Other.Origin)};
        }
    };

    /**
     * Reads a glTF binary file without an engine: the JSON, the nodes at rest and the numbers of
     * its accessors. Every index and range of the file is checked, because users upload such files.
     * The reader keeps a pointer to Data: the bytes must live as long as it.
     */
    class FNpcifyGlb
    {
    public:
        struct FImageSize
        {
            int64_t Width = 0;
            int64_t Height = 0;
        };

        /** False when the bytes are not a glTF binary file. */
        bool Open(const uint8_t* InData, size_t InSize);

        const FNpcifyMsgPackValue& Json() const { return Root; }
        /** An entry of an array at the top of the JSON, or null. */
        const FNpcifyMsgPackValue* Item(const char* Array, int64_t Index) const;
        size_t Count(const char* Array) const;

        /** The numbers of an accessor, Components for each entry. False when it cannot be read. */
        bool ReadAccessor(int64_t Index, std::vector<float>& Out, int& Components) const;

        /** False when a node is its own ancestor or has two parents: an engine may never end on such a file. */
        bool IsTree() const;
        /** The triangles that the meshes of the file draw, by the numbers of its accessors. */
        int64_t CountTriangles() const;
        /** The size of an image inside the file (PNG, JPEG or WebP), from its header. False: not known. */
        bool ReadImageSize(int64_t Index, FImageSize& Out) const;
        /** The same for the bytes of an image. */
        static bool ImageSizeOf(const uint8_t* Data, size_t Size, FImageSize& Out);

        const std::vector<int>& Parents() const { return NodeParents; }
        const std::vector<FNpcifyTransform>& Worlds() const { return NodeWorlds; }
        /** The nodes of the default scene, a parent before its children. */
        const std::vector<int>& SceneOrder() const { return NodeOrder; }

        /** Field[Key] as a whole number, or Default. */
        static int64_t Integer(const FNpcifyMsgPackValue& Value, const char* Key, int64_t Default = -1);
        static const std::vector<FNpcifyMsgPackValue>& Array(const FNpcifyMsgPackValue& Value, const char* Key);

    private:
        bool ReadNumbers(
            int64_t View,
            int64_t Offset,
            int64_t ComponentType,
            bool bNormalized,
            int Components,
            size_t Count,
            std::vector<float>& Out) const;
        bool ViewRange(int64_t View, const uint8_t*& Start, size_t& Size, int64_t& Stride) const;
        void ReadNodes();

        const uint8_t* Binary = nullptr;
        size_t BinarySize = 0;
        FNpcifyMsgPackValue Root;
        std::vector<int> NodeParents;
        std::vector<int> NodeOrder;
        std::vector<FNpcifyTransform> NodeWorlds;
    };
}
