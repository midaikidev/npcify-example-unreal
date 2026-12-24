#pragma once

#include "Core/NpcifyLiveMotion.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Npcify
{
    /** A box of the room, metres. */
    struct FNpcifyRoomBox
    {
        FNpcifyVec3 Min;
        FNpcifyVec3 Max;
    };

    /** A picture behind an opening of a room: a rectangle in the room (packages/scene-generator/docs/scene-asset.md). */
    struct FNpcifyRoomPicture
    {
        std::string File;
        FNpcifyVec3 Center;
        /** The direction of the picture's columns, left to right. Its rows go down. */
        FNpcifyVec3 Right{1.0, 0.0, 0.0};
        double Width = 0.0;
        double Height = 0.0;
        /** A small copy of the picture (RGB, sRGB values) for the light of the room. Empty: black. */
        int PixelsWide = 0;
        int PixelsHigh = 0;
        std::vector<uint8_t> Pixels;

        FNpcifyVec3 Normal() const { return FNpcifyVec3::Cross(Right, {0.0, 1.0, 0.0}); }
        /** The distance along Way (in lengths of Way) from Eye to the rectangle, or -1. U and V are 0 to 1. */
        double Hit(const FNpcifyVec3& Eye, const FNpcifyVec3& Way, double& U, double& V) const;
    };

    /** The limits of a splat file. The files come from a network: a small file can ask for any memory. */
    struct FNpcifySplatLimits
    {
        size_t MaxBytes = 64U * 1024U * 1024U;
        uint32_t MaxPoints = 2500000U;
    };

    /**
     * The splats of a room (SPZ version 2), as rows of texels for a shader, the sort for an eye and the
     * light at a point. Decode, Sort and Light are slow: call them on a background thread.
     */
    class FNpcifySplatCloud
    {
    public:
        /** Texels in a row of each texture. */
        static constexpr int Width = 1024;

        /**
         * Reads the file. The splats in a box of Cuts do not show (the painted glass of a window).
         * False with OutError when the file is damaged, too large or not SPZ version 2.
         */
        bool Decode(
            const uint8_t* Data,
            size_t Size,
            const std::vector<FNpcifyRoomBox>& Cuts,
            std::string& OutError,
            const FNpcifySplatLimits& Limits = FNpcifySplatLimits());

        int GetCount() const { return Count; }
        int GetTotal() const { return Total; }
        int GetRows() const { return (Count + Width - 1) / Width; }
        /** Four floats a splat: the place and 1. */
        const std::vector<float>& GetPositions() const { return Positions; }
        /** Four bytes a splat: sRGB and alpha. */
        const std::vector<uint8_t>& GetColors() const { return Colors; }
        /** Four bytes a splat: the size on each axis is exp(byte / 16 - 10). */
        const std::vector<uint8_t>& GetScales() const { return Scales; }
        /** Four bytes a splat: x, y and z of the rotation are byte / 127.5 - 1, and w is positive. */
        const std::vector<uint8_t>& GetTurns() const { return Turns; }

        /**
         * The splats that Eye can see, the farthest first, as texels (-1: none). Forward and MinCos make a
         * cone: a splat outside it is left out (MinCos -1: all directions). A splat behind a picture is
         * left out. Returns the number of splats.
         */
        int Sort(
            const FNpcifyVec3& Eye,
            const FNpcifyVec3& Forward,
            double MinCos,
            const std::vector<FNpcifyRoomPicture>& Pictures,
            std::vector<float>& OutOrder) const;

        /** The six views of a light measure: linear RGB, Side x Side pixels for each entry of LightFaces. */
        static constexpr int LightSide = 32;
        using FLightViews = std::array<std::vector<float>, 6>;
        /** Draws the views at Center on the processor, with the rules of the web's splat shader. */
        FLightViews DrawLightViews(const FNpcifyVec3& Center, const std::vector<FNpcifyRoomPicture>& Pictures) const;
        /** The forward and the up direction of a view. */
        static void LightFace(int Face, FNpcifyVec3& Forward, FNpcifyVec3& Up);

    private:
        int Count = 0;
        int Total = 0;
        std::vector<float> Positions;
        std::vector<uint8_t> Colors;
        std::vector<uint8_t> Scales;
        std::vector<uint8_t> Turns;
    };
}
