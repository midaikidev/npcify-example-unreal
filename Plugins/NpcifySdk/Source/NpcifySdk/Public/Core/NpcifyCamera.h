#pragma once

#include "Core/NpcifyLiveMotion.h"

#include <array>
#include <optional>
#include <utility>
#include <vector>

namespace Npcify
{
    /** The camera presets of the web renderer (packages/vrm-renderer/src/core/camera.ts). */
    enum class ENpcifyCameraMode
    {
        FullBody,
        Face,
        Galgame,
    };

    /** The camera that a character stores: a change of the offset from the preset's target to its camera. */
    struct FNpcifyCameraTransform
    {
        FNpcifyVec3 Translation;
        FNpcifyQuat Quaternion;
        FNpcifyVec3 Scale{1.0, 1.0, 1.0};
    };

    /** A place of the camera and what it looks at, in metres (Y up, the character faces +Z). */
    struct FNpcifyCameraView
    {
        FNpcifyVec3 Position;
        FNpcifyVec3 Target;
    };

    struct FNpcifyBounds
    {
        FNpcifyVec3 Min;
        FNpcifyVec3 Max;
    };

    struct FNpcifyModelPlace
    {
        FNpcifyVec3 Base;
        double Scale = 1.0;

        FNpcifyVec3 ToModel(const FNpcifyVec3& P) const { return Base + P * Scale; }
        FNpcifyVec3 ToPreset(const FNpcifyVec3& P) const { return (P - Base) * (1.0 / Scale); }
    };

    /** The numbers of the presets and of the framing. They are the numbers of the web renderer. */
    class FNpcifyCameraViews
    {
    public:
        static constexpr double FovDegrees = 45.0;
        static constexpr double CharacterHeight = 1.8;
        /** Metres beside the body for what swings, and the free share of the picture above and below. */
        static constexpr double SwingRoom = 0.2;
        static constexpr double FrameMargin = 0.06;

        static FNpcifyCameraView Preset(ENpcifyCameraMode Mode, const FNpcifyCameraTransform& Transform = {});
        /** The reverse of Preset: the transform that puts the camera at Position. */
        static FNpcifyCameraTransform TransformFromPosition(ENpcifyCameraMode Mode, const FNpcifyVec3& Position);
        /** The distance at which a character of 1.8 m fits in the picture. */
        static double MaxDistance(ENpcifyCameraMode Mode);
        /** Where the space of the presets (feet at 0, 1.8 m high) is for a model of any size. */
        static FNpcifyModelPlace PlaceOf(const FNpcifyBounds& Bounds);
        /** A camera in front of Bounds that shows all of them (motion-camera.ts). */
        static FNpcifyCameraView FullBody(const FNpcifyBounds& Bounds, double Aspect);
        /** The bounds at rest, stretched by how far a motion carries the hips. */
        static FNpcifyBounds WithTravel(const FNpcifyBounds& Bounds, const FNpcifyBounds& Travel);
        /** The radius of the camera against the body, from its near plane. */
        static double CollisionRadius(double Near, double Aspect);
    };

    /** A capsule of the body; a sphere when Start and End are the same point. */
    struct FNpcifyCameraCapsule
    {
        FNpcifyVec3 Start;
        FNpcifyVec3 End;
        double Radius = 0.0;
    };

    /** The joints of the body that the camera stays out of. A missing joint has no value. */
    struct FNpcifyCameraJoints
    {
        std::optional<FNpcifyVec3> Head, Neck, Chest, Hips;
        std::optional<FNpcifyVec3> LeftUpperArm, LeftLowerArm, RightUpperArm, RightLowerArm;
        std::optional<FNpcifyVec3> LeftUpperLeg, LeftLowerLeg, RightUpperLeg, RightLowerLeg;
    };

    /** The free space round the body as a distance field (camera-solver.ts). */
    class FNpcifyCameraBody
    {
    public:
        FNpcifyCameraBody() = default;
        FNpcifyCameraBody(std::vector<FNpcifyCameraCapsule> InCapsules, double Padding);
        /** The capsules of a character, or of a standing person when no joint is known. */
        static std::vector<FNpcifyCameraCapsule> FromJoints(const FNpcifyCameraJoints& Joints);

        bool IsEmpty() const { return Capsules.empty(); }
        /** The free distance at P (negative in the body), and the way out. */
        double FreeDistance(const FNpcifyVec3& P, FNpcifyVec3& Normal) const;
        /** The free place nearest to P. */
        FNpcifyVec3 Settle(const FNpcifyVec3& P) const;
        /** Moves From to To without going into the body: at a surface the motion goes along it. */
        FNpcifyVec3 Slide(const FNpcifyVec3& From, const FNpcifyVec3& To) const;

    private:
        std::vector<FNpcifyCameraCapsule> Capsules;
    };

    struct FNpcifyOrbitInput
    {
        FNpcifyVec3 Target;
        /** Where the input puts the camera. */
        FNpcifyVec3 Wanted;
        double DeltaSeconds = 0.0;
        const FNpcifyCameraBody* Body = nullptr;
        bool Snap = false;
    };

    struct FNpcifyOrbitResult
    {
        FNpcifyVec3 Position;
        /** The input camera to keep: turned to the camera's direction when the body held the turn. */
        FNpcifyVec3 Wanted;
        double Reachable = 0.0;
        bool Limited = false;
        bool Held = false;
    };

    /** The orbit camera that never goes into the body (orbit-camera.ts has the rules). */
    class FNpcifyOrbitSolver
    {
    public:
        void Reset() { Shown.reset(); }
        FNpcifyOrbitResult Solve(const FNpcifyOrbitInput& Input);

    private:
        std::optional<double> Place(const FNpcifyOrbitInput& Input, const FNpcifyVec3& Way, double Wanted, double Push);
        static bool IsFree(const FNpcifyOrbitInput& Input, const FNpcifyVec3& Way, double Radius);

        std::optional<FNpcifyVec3> Shown;
        FNpcifyVec3 LastTarget;
        FNpcifyVec3 LastWanted;
        FNpcifyVec3 Direction{0.0, 0.0, 1.0};
        double Radial = 0.0;
        double WantedDistance = 0.0;
        /** The side of the body part that the camera took last: -1 in front of it, 1 past it. */
        int Side = 0;
        std::optional<double> ShownDistance;
    };

    /** What a frame shows. */
    struct FNpcifyCameraFrame
    {
        FNpcifyVec3 Position;
        /** The axes of the camera: it looks along -Back. */
        FNpcifyVec3 Right{1.0, 0.0, 0.0};
        FNpcifyVec3 Up{0.0, 1.0, 0.0};
        FNpcifyVec3 Back{0.0, 0.0, 1.0};
        double Near = 0.1;
    };

    /**
     * The camera of a character view: turn and zoom about a target, the free camera, the return to
     * the start view, and the rule that the camera stays out of the body. The input methods add up
     * what the fingers did; Update applies it once a frame. The speeds do not depend on the frame rate.
     */
    class FNpcifyCameraRig
    {
    public:
        static constexpr double NearPlane = 0.1;
        static constexpr double FreeMinDistance = 0.15;
        static constexpr double FreeTargetRadius = 1.2;

        /** The start view. The camera goes there at once. */
        void SetHome(const FNpcifyCameraView& View);
        const FNpcifyCameraView& GetHome() const { return Home; }
        /** The distance limits of a zoom. A free camera has its own, and its target can move. */
        void SetLimits(double InMinDistance, double InMaxDistance);
        void SetFree(bool bInFree);

        /** One finger or the left button: a full turn for one height of the view. */
        void Drag(double DX, double DY, double ViewHeight);
        /** Two fingers or the right button: the picture follows the fingers. Only for a free camera. */
        void Pan(double DX, double DY, double ViewHeight);
        /** The scale of the distance (above 1: farther), toward a point of the view (0 to 1). */
        void Zoom(double Factor, double X = 0.5, double Y = 0.5);
        /** The scale of a wheel step. A positive Stretch goes farther. */
        static double WheelFactor(double Stretch);
        /** A held move, each axis -1 to 1. Only for a free camera. */
        void Move(double Forward, double Right, double Up);
        void ReturnHome(bool bAnimate);
        /** Drops the motion that the damping still holds. */
        void Stop();

        /** Moves the camera by one frame. Body: capsules without the camera's radius, or null. */
        FNpcifyCameraFrame Update(
            double DeltaSeconds,
            double Aspect,
            const std::vector<FNpcifyCameraCapsule>* Body);

        /** The input camera: what a character stores. */
        FNpcifyCameraView GetView() const { return {Intent, Target}; }
        bool IsAway() const;
        /** True while the camera moves by itself (damping, a held move, the return). */
        bool IsMoving() const;

    private:
        struct FFlight
        {
            double Elapsed = 0.0;
            FNpcifyVec3 FromTarget;
            FNpcifyVec3 FromDirection;
            double FromDistance = 0.0;
            FNpcifyQuat Turn;
        };
        struct FLast
        {
            double Wanted = 0.0;
            double Shown = 0.0;
            FNpcifyVec3 Direction;
            FNpcifyVec3 Intent;
            FNpcifyVec3 Target;
        };

        double MinLimit() const;
        double MaxLimit() const;
        void Fly(double DeltaSeconds);
        void Navigate(double DeltaSeconds);
        void Orbit(double Share, double Aspect);
        void ReleaseWindUp();
        FNpcifyCameraFrame Resolve(double DeltaSeconds, double Aspect, const std::vector<FNpcifyCameraCapsule>* Body);

        FNpcifyCameraView Home;
        FNpcifyVec3 Intent{0.0, 0.0, 1.0};
        FNpcifyVec3 Target;
        double MinDistance = 0.0;
        double MaxDistance = 1.0e9;
        bool bFree = false;

        double TurnLeft = 0.0;
        double TurnUp = 0.0;
        FNpcifyVec3 PanLeft;
        double Scale = 1.0;
        double ZoomX = 0.5;
        double ZoomY = 0.5;
        bool bInput = false;
        FNpcifyVec3 Held;
        FNpcifyVec3 Velocity;
        std::optional<FFlight> Flight;
        std::optional<FLast> Last;
        FNpcifyOrbitSolver Solver;
    };
}
