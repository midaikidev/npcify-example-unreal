#pragma once

#include "Core/NpcifyLiveMotion.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Npcify
{
    class FNpcifyGlb;

    /** How far a point is inside a part of the body (0 or less: outside), and the way out. */
    struct FNpcifyMapHit
    {
        double Depth = 0.0;
        FNpcifyVec3 Direction;
        /** The way out sideways, when Direction leaves through an end of the part. */
        bool bSide = false;
        double SideDepth = 0.0;
        FNpcifyVec3 SideDirection;
    };

    /**
     * The outer surface of a body part: around an axis of one bone, in the rest pose, the largest
     * distance of the surface for each height and angle (hand-clearance-core.ts).
     */
    struct FNpcifyRadialMap
    {
        static constexpr double HeightStep = 0.02;
        static constexpr int AngleBins = 24;

        int Bone = -1;
        /** A loose part on spring or other secondary bones: a skirt, a coat tail. */
        bool bCloth = false;
        bool bOpenTop = true;
        bool bOpenBottom = true;
        FNpcifyVec3 Origin;
        FNpcifyVec3 Axis;
        FNpcifyVec3 Reference;
        FNpcifyVec3 Binormal;
        double Start = 0.0;
        int Heights = 0;
        std::vector<float> Radius;
        std::array<float, AngleBins> Top{};
        std::array<float, AngleBins> Bottom{};
        double MaxRadius = 0.0;

        /** False with too few points. */
        static bool Build(
            const FNpcifyVec3& Origin,
            const FNpcifyVec3& Axis,
            const std::vector<FNpcifyVec3>& Points,
            FNpcifyRadialMap& Out);
        FNpcifyMapHit Query(const FNpcifyVec3& Point) const;
        /** How far a point goes along a unit direction to leave the part (infinite: farther than 0.3 m). */
        double EscapeAlong(const FNpcifyVec3& Point, const FNpcifyVec3& Direction) const;
    };

    /** The body of a character as its hands must see it (hand-body.ts). Read-only after Build. */
    struct FNpcifyHandBody
    {
        /** A point of the skin or the clothes near the hips, with the bones of the body that move it. */
        struct FSeatPoint
        {
            FNpcifyVec3 Rest;
            std::array<int, 4> Bones{};
            std::array<float, 4> Weights{};
        };

        struct FHandPoint
        {
            int Bone = -1;
            FNpcifyVec3 Rest;
        };

        /** The VRM names of the bones, a parent before its children. */
        std::vector<std::string> Bones;
        std::vector<int> Parent;
        std::vector<FNpcifyVec3> Rest;
        std::vector<FNpcifyRadialMap> Maps;
        /** Left, right. */
        std::array<std::vector<FHandPoint>, 2> Hands;
        std::array<double, 2> HandLength{};
        std::vector<FSeatPoint> Seat;
        FNpcifyVec3 Forward{0.0, 0.0, 1.0};
        std::optional<FNpcifyVec3> Mouth;
        /** The file has the body toward -Z (VRM 0.x): this body is turned round. */
        bool bTurned = false;

        int Find(const std::string& Bone) const;

        /**
         * Reads the body of a VRM file in its rest pose. The body faces +Z: that of a VRM 0.x file
         * is turned, so a frame for it must be turned too (x and z negated). Null when the character has no body that the hands can use.
         */
        static std::shared_ptr<const FNpcifyHandBody> Build(const FNpcifyGlb& Glb);

        /**
         * The height of the lowest point below the hips in a pose (seatContactOf of the web): what a seat touches.
         * Turns: the rotation of each bone away from the rest pose. Empty: no such point.
         */
        std::optional<double> SeatContact(const std::vector<FNpcifyQuat>& Turns, const FNpcifyVec3& Hips) const;
    };

    /** One frame of a clip: the rotation of each bone of the body away from the rest pose, by bone. */
    using FNpcifyHandFrame = std::vector<FNpcifyQuat>;

    /**
     * Keeps the hands of a clip out of the character's body, and a hand on the face of the source
     * motion on the character's face, by the rules of the web renderer (hand-clearance.ts,
     * face-reach.ts, resting-arm.ts). It runs once for a clip, not in each frame.
     */
    class FNpcifyHandClearance
    {
    public:
        /** The distance kept between the hand and the body, in metres. */
        static constexpr double Margin = 0.008;

        /**
         * Corrects the arms in Frames. FaceReach: the clip comes from Npcify's motion generator
         * (IsGeneratedMotion). Returns the bones whose rotations changed.
         */
        static std::vector<int> Apply(const FNpcifyHandBody& Body, std::vector<FNpcifyHandFrame>& Frames, bool bFaceReach);
        /** The hips of the skeleton of Npcify's motion generator at rest. */
        static bool IsGeneratedMotion(const FNpcifyVec3& RestHips);

        static std::vector<int> ReachFace(const FNpcifyHandBody& Body, std::vector<FNpcifyHandFrame>& Frames);
        static std::vector<int> ClearHands(const FNpcifyHandBody& Body, std::vector<FNpcifyHandFrame>& Frames);
        /** The deepest point of a hand (0 left, 1 right) in the body: 0 when it is out of the body. */
        static double Depth(const FNpcifyHandBody& Body, const FNpcifyHandFrame& Frame, int Side);
    };
}
