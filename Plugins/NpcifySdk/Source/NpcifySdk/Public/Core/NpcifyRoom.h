#pragma once

#include "Core/NpcifyCamera.h"
#include "Core/NpcifyDeviceLook.h"
#include "Core/NpcifyRoomLight.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Npcify
{
    /** The addresses of a scene's files (the answer of GET /scenes/:id/files). */
    struct FNpcifyRoomUrls
    {
        std::string Manifest;
        std::string Splat;
        std::string Collider;
        /** The window pictures by their name in the manifest. */
        std::map<std::string, std::string> Pictures;

        static std::string Endpoint(const std::string& BaseUrl, const std::string& SceneId, const std::string& CharacterId);
        /** Throws std::exception when the answer cannot be read or has no manifest, splat or collider. */
        static FNpcifyRoomUrls Parse(const std::string& Json);
    };

    /**
     * What a first-person view reads from `scene.json` (packages/scene-generator/docs/scene-asset.md).
     * The frame of a room: metres, +Y up, the corner of the floor at 0. A heading of 0 faces +Z.
     */
    struct FNpcifyRoomManifest
    {
        struct FAnchor
        {
            std::string Id;
            std::string Type;
            FNpcifyVec3 Floor;
            bool bStand = false;
            FNpcifyVec3 Stand;
            bool bSeatApproved = false;

            /** Where a standing character is at the anchor. */
            FNpcifyVec3 StandPoint() const { return bStand && Type != "spot" ? Stand : Floor; }
        };

        std::string Name;
        std::string Title;
        std::string Provenance;
        int Revision = 0;
        /** Y of Max is the height of the room. */
        FNpcifyRoomBox Bounds;
        FNpcifyRoomBox CameraBox;
        std::vector<FAnchor> Anchors;
        bool bSpawn = false;
        FNpcifyVec3 SpawnPlayer;
        FNpcifyVec3 SpawnCharacter;
        std::vector<FNpcifyRoomPicture> Pictures;
        /** The splats in these boxes do not show. */
        std::vector<FNpcifyRoomBox> Cuts;
        double MaxTint = 1.15;
        double GainLow = 0.05;
        double GainHigh = 1.0;
        FNpcifyRoomLightFallback Light;
        std::string SplatFile;
        std::string ColliderFile;

        static constexpr size_t MaxBytes = 4U * 1024U * 1024U;
        static constexpr size_t MaxPictures = 16;

        /** Throws std::exception when the text is not a scene file of version 1. */
        static FNpcifyRoomManifest Parse(const std::string& Json);
        /** True for a file name that stays in the folder of the scene. */
        static bool IsFileName(const std::string& Name);

        /** The player's first place without a spawn. */
        FNpcifyVec3 PlayerStart() const;
    };

    /** The shapes of a room (collider.glb) and what a camera can do in it (scene-room.ts, scene-camera-field.ts). */
    class FNpcifyRoomShape
    {
    public:
        static constexpr size_t MaxTriangles = 200000;

        /** Throws std::exception when the file cannot be read. */
        static std::shared_ptr<const FNpcifyRoomShape> Read(const uint8_t* Data, size_t Size, const FNpcifyRoomManifest& Manifest);

        /** Out of the room or in a solid part. */
        bool InsideSolid(const FNpcifyVec3& P) const;
        /** The distance to the nearest surface that is not the floor. */
        double Clearance(const FNpcifyVec3& P) const;
        /** Nothing but the floor is between From and To. */
        bool Sees(const FNpcifyVec3& From, const FNpcifyVec3& To) const;
        /** A body can walk in a straight line between two floor points. The last 0.25 m is not checked. */
        bool WalkClear(const FNpcifyVec3& From, const FNpcifyVec3& To) const;
        /** The free distance of a camera at P (negative: not a place for a camera), and the way out. */
        double FreeDistance(const FNpcifyVec3& P, FNpcifyVec3& Normal) const;
        /** The eyes of a standing player can be at P. */
        bool EyesFree(const FNpcifyVec3& P) const;
        size_t GetTriangleCount() const;

    private:
        struct FPlane
        {
            FNpcifyVec3 N;
            double D = 0.0;
        };
        struct FPart
        {
            bool bFloor = false;
            bool bCeiling = false;
            FNpcifyRoomBox Box;
            std::vector<std::array<FNpcifyVec3, 3>> Triangles;
            /** Convex pieces (furniture and the door). */
            std::vector<std::vector<FPlane>> Solids;
        };

        void AddPart(const std::string& Name, std::vector<std::array<FNpcifyVec3, 3>> Triangles);
        const FPart* SolidAt(const FNpcifyVec3& P) const;
        double Nearest(const FNpcifyVec3& P, const FPart* Only, FNpcifyVec3& Out) const;

        FNpcifyRoomBox Bounds;
        FNpcifyRoomBox CameraBox;
        std::vector<FPart> Parts;
    };

    /** Where the character and the player are when a room shows (firstPlaces of first-person.ts). */
    struct FNpcifyRoomPlaces
    {
        static constexpr double EyeStanding = 1.55;

        /** The feet of the character, and the direction of its front. */
        FNpcifyVec3 Character;
        double Heading = 0.0;
        /** The eyes of the player. */
        FNpcifyVec3 Eyes;

        /** BodyScale: the height of the character's hips over 1.028 m, at a body height of 1.8 m. Throws when the room has no place. */
        static FNpcifyRoomPlaces Find(const FNpcifyRoomManifest& Manifest, const FNpcifyRoomShape& Shape, double BodyScale = 1.0);
        static double EyeHeight(double BodyScale);
        /** The points of a standing body, from the top to the feet. */
        std::array<FNpcifyVec3, 7> BodyPoints() const;
        /** The point between the eyes and the chest that the player looks at. */
        FNpcifyVec3 LookPoint(const FNpcifyVec3& From) const;
        /** Where the light of the character is measured. */
        FNpcifyVec3 LightPoint() const { return Character + FNpcifyVec3(0.0, 0.9, 0.0); }
    };

    /** A view of the eyes: degrees, first yaw about +Y and then pitch. 0 and 0 look along -Z. */
    struct FNpcifyEyeView
    {
        FNpcifyVec3 Position;
        double Yaw = 0.0;
        double Pitch = 0.0;

        /** The axes of the camera: it looks along -Back. */
        void Axes(FNpcifyVec3& Right, FNpcifyVec3& Up, FNpcifyVec3& Back) const;
    };

    /**
     * The player's eyes in a room, at one place (PlayerEyes of shot-camera.ts without the walk): a drag
     * turns them, a pinch leans them at most 0.3 m, and a reset takes 0.45 s.
     */
    class FNpcifyRoomEyes
    {
    public:
        static constexpr double PitchLimit = 70.0;
        static constexpr double LeanReach = 0.3;
        static constexpr double NearestToBody = 1.0;
        /** Metres of a lean for a unit of the web's wheel. */
        static constexpr double LeanPerStretch = 0.0015;

        FNpcifyRoomEyes(std::shared_ptr<const FNpcifyRoomShape> InShape, const FNpcifyRoomPlaces& InPlaces);

        /** The share of the picture below that the app covers (0 to 0.7): the look point goes to the middle of the rest. */
        void SetCovered(double Share);
        /** One finger: a turn of 90 degrees for one height of the view. */
        void Drag(double DX, double DY, double ViewHeight);
        /** Leans along the view, metres. Never into the room's parts or too near to the character. */
        void Lean(double Forward);
        void Recenter(bool bAnimate);
        void Update(double DeltaSeconds);

        /** The turn of the phone in this frame. */
        void SetDevice(const FNpcifyDeviceTurn& Turn);
        /** The turn of the phone is zero now, and the view does not move. */
        void AbsorbDevice();

        FNpcifyEyeView GetView() const;
        /** The player turned or leaned the eyes. */
        bool IsAway() const { return bFree || Offset.Length() > 1e-6 || std::max(std::fabs(Device.Yaw), std::fabs(Device.Pitch)) > FNpcifyDeviceLook::AwayDegrees; }

        /** Where a lean from From to To ends: along the room's parts and round the character, never into them. */
        static FNpcifyVec3 SlideLean(const FNpcifyRoomShape& Shape, const FNpcifyVec3& Eyes, const std::array<FNpcifyVec3, 7>& Body, const FNpcifyVec3& From, const FNpcifyVec3& To);

    private:
        FNpcifyEyeView Goal() const;

        std::shared_ptr<const FNpcifyRoomShape> Shape;
        FNpcifyRoomPlaces Places;
        FNpcifyVec3 Offset;
        double Yaw = 0.0;
        double Pitch = 0.0;
        FNpcifyDeviceTurn Device;
        double Bottom = -1.0;
        bool bFree = false;
        /** The reset: seconds since its start, or -1. */
        double Back = -1.0;
        FNpcifyVec3 BackOffset;
        double BackYaw = 0.0;
        double BackPitch = 0.0;
    };

    /**
     * A picture of a room that is wider than the screen (splat-view.ts): from the same eye, it shows the
     * room for each turn that stays in it.
     */
    struct FNpcifyWideView
    {
        static constexpr int MaxSide = 1536;

        FNpcifyEyeView View;
        /** Half the size on a plane one metre in front of the eye. */
        double HalfWidth = 1.0;
        double HalfHeight = 1.0;
        int PixelsWide = 1;
        int PixelsHigh = 1;

        /** The picture for a view of FovDegrees (vertical) and Aspect on a screen of ScreenHeight pixels. */
        static FNpcifyWideView For(const FNpcifyEyeView& View, double FovDegrees, double Aspect, double ScreenHeight);
        /** How far the corners of a view are out from the middle: under 1 the picture covers the view. Another eye: infinity. */
        double Reach(const FNpcifyEyeView& Other, double FovDegrees, double Aspect) const;
        /** One of six square pictures of Side pixels round an eye: ahead (-Z), left, back, right, up and down. */
        static FNpcifyWideView Around(const FNpcifyVec3& Eye, int Face, int Side);
        /** The cosine of the cone round the picture. */
        double ConeCosine(double Margin) const;
    };
}
