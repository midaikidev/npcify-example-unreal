#pragma once

#include "Core/NpcifySplat.h"

#include <array>
#include <optional>

namespace Npcify
{
    /**
     * The light of a character in a splat room, with the rules of the web (clients/web-client/src/scene/
     * scene-light.ts and lightCharacter of scene-stage-parts.ts). All colours are linear, in the units of
     * three.js: a surface that faces the light sends back colour x irradiance / PI. The room frame has +Y up.
     */
    struct FNpcifyRoomLight
    {
        /** The spherical harmonics of the light without the key light. */
        std::array<FNpcifyVec3, 9> Rest{};
        /** The direction to the key light. */
        FNpcifyVec3 KeyDirection{0.0, 1.0, 0.0};
        FNpcifyVec3 KeyColor;
        /** Shadowed light over full light, for a floor. */
        FNpcifyVec3 Tint;
        FNpcifyVec3 Mean;

        /** From the six views of FNpcifySplatCloud::DrawLightViews. */
        static FNpcifyRoomLight FromViews(const FNpcifySplatCloud::FLightViews& Views);
        static FNpcifyVec3 IrradianceAt(const std::array<FNpcifyVec3, 9>& Terms, const FNpcifyVec3& Normal);
        /** The light limit of the asset: less colour than MaxTint, a mean brightness from Low to High. */
        FNpcifyRoomLight Limited(double MaxTint, double Low, double High) const;
    };

    /** The light that a room file gives for a renderer that cannot measure (`light` of scene.json). */
    struct FNpcifyRoomLightFallback
    {
        FNpcifyVec3 KeyColor{1.0, 1.0, 1.0};
        double KeyIntensity = 1.5;
        FNpcifyVec3 KeyDirection{0.0, 0.5, 0.8660254037844386};
        FNpcifyVec3 Sky{0.8, 0.8, 0.8};
        FNpcifyVec3 Ground{0.3, 0.3, 0.3};
        double HemisphereIntensity = 1.5;
    };

    /** What a character material needs: a light from the sky and the ground, and one key light. */
    struct FNpcifyCharacterLight
    {
        FNpcifyVec3 Sky;
        FNpcifyVec3 Ground;
        FNpcifyVec3 KeyDirection{0.0, 1.0, 0.0};
        FNpcifyVec3 KeyColor;
        /** The light on a face, as a share of the plain chat look, before the floor below. */
        double FaceLevel = 0.0;
        /** What the floor multiplied (1: nothing). */
        double Gain = 1.0;

        /** The face keeps this share of the plain chat look in a dark room. */
        static constexpr double FaceFloor = 0.85;

        static FNpcifyCharacterLight From(
            const std::optional<FNpcifyRoomLight>& Light,
            const FNpcifyRoomLightFallback& Fallback,
            double Floor = FaceFloor);
    };
}
