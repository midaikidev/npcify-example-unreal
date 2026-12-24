#pragma once

#include "Core/NpcifyProtocol.h"
#include "Core/NpcifyRoom.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

/**
 * The staged performance of a room (docs/scene-performance.md): what a reply asks for, the places of the
 * room, and where the character and the player stand. The rules are those of clients/web-client/src/scene/.
 * A floor point has a Y of 0.
 */
namespace Npcify
{
    enum class ENpcifyShotTransition
    {
        Move,
        Turn,
        Push,
        Hold,
    };

    /** One shot of a reply (StagingShot of packages/ts-shared/src/scene-performance.ts). All places are names. */
    struct FNpcifyShot
    {
        std::string Place;
        /** stand, walk, sit, touch or look. */
        std::string Action;
        std::string Gaze = "player";
        std::string Player = "stay";
        std::string Look = "her";
        /** left, right or auto. */
        std::string Side = "auto";
        ENpcifyShotTransition Transition = ENpcifyShotTransition::Move;
        double Seconds = 0.0;

        /** Reads a shot of a reply, also of an older one. False when it is not a shot. */
        static bool Read(const FNpcifyMsgPackValue& Value, FNpcifyShot& Out);
        std::string Key() const;
    };

    enum class ENpcifyLookLevel
    {
        Eyes,
        Head,
        Chest,
        Body,
    };

    /** From the start of a dialogue line (1 is the first) the character looks at Target. */
    struct FNpcifyLook
    {
        int Line = 1;
        /** player, away, down, up, a thing or an anchor. */
        std::string Target;
        ENpcifyLookLevel Level = ENpcifyLookLevel::Eyes;

        static bool Read(const FNpcifyMsgPackValue& Value, FNpcifyLook& Out);
    };

    /** Where the character stands or sits. */
    struct FNpcifyBodyPlace
    {
        /** Empty: a place without a name. */
        std::string Anchor;
        FNpcifyVec3 Position;
        double Heading = 0.0;
        bool bSit = false;
        /** The height of the hips on a seat. */
        double Hips = 0.0;

        FNpcifyVec3 Eyes() const { return {Position.X, bSit ? Hips + 0.7 : 1.64, Position.Z}; }
        FNpcifyVec3 Chin() const { return {Position.X, bSit ? Hips + 0.6 : 1.52, Position.Z}; }
        FNpcifyVec3 Chest() const { return {Position.X, bSit ? Hips + 0.4 : 1.3, Position.Z}; }
        /** The points of the body, from the top to the feet. */
        std::array<FNpcifyVec3, 7> Points() const;
        /** The point between the eyes and the chest that the player at From looks at. */
        FNpcifyVec3 LookPoint(const FNpcifyVec3& From) const;
    };

    /** Where the player is: the floor point, the height of the eyes, and the thing that the player sits on. */
    struct FNpcifyPlayerSpot
    {
        FNpcifyVec3 Position;
        double Eye = FNpcifyRoomPlaces::EyeStanding;
        std::string Seat;

        FNpcifyVec3 EyePoint() const { return {Position.X, Eye, Position.Z}; }
    };

    /** The part of `scene.json` that only a staged performance reads. A damaged entry is left out. */
    struct FNpcifySceneScript
    {
        struct FThing
        {
            std::string Id;
            std::string Category;
            FNpcifyVec3 Floor;
            FNpcifyVec3 Size;
            double Elevation = 0.0;
        };
        struct FAnchor
        {
            std::string Id;
            std::string Type;
            FNpcifyVec3 Floor;
            bool bStand = false;
            FNpcifyVec3 Stand;
            /** The heading of a standing character. */
            double Heading = 0.0;
            /** The seat check of the asset is good, for a body of a scale from MinScale to MaxScale. */
            bool bSeat = false;
            double MinScale = 0.0;
            double MaxScale = 1.0e5;
            double SeatHeading = 0.0;
            /** The top of the seat. Without it nobody settles on it. */
            bool bSeatTop = false;
            double SeatTop = 0.45;
            /** The hips of the clips are this much below the top. */
            double Sink = 0.0;
            bool bBed = false;
            /** The body and the player of the asset's own framing. */
            bool bStaged = false;
            FNpcifyVec3 StagedBody;
            FNpcifyVec3 StagedPlayer;

            /** Scale: see FNpcifyRoomPlaces::Find; 0 for each body. The character sits on a seat that fits when bSit. */
            FNpcifyBodyPlace Place(bool bSit = false, double Scale = 0.0) const;
            /** The character can go there: it can sit there, or stand beside it. */
            bool IsUsable() const { return Type != "sit" || bSeat || bStand; }
        };
        struct FLaneNode
        {
            std::string Id;
            FNpcifyVec3 Floor;
        };
        struct FLaneEdge
        {
            size_t A = 0;
            size_t B = 0;
            double Length = 0.0;
        };

        static constexpr size_t MaxItems = 4096;

        /** The character has no clips to sit: each seat is a place to stand beside it. */
        void CloseSeats();

        std::vector<FThing> Things;
        std::vector<FAnchor> Anchors;
        bool bLanes = false;
        std::vector<FLaneNode> Nodes;
        std::vector<FLaneEdge> Edges;
        bool bSpawn = false;
        FNpcifyVec3 SpawnPlayer;
        FNpcifyVec3 SpawnCharacter;

        /** Json is the text that Manifest came from. Throws std::exception when it is not JSON. */
        static FNpcifySceneScript Parse(const std::string& Json, const FNpcifyRoomManifest& Manifest);

        const FAnchor* FindUsable(const std::string& Id) const;
        /** The point of a thing or an anchor that eyes look at. False when the room has none of this name. */
        bool PointOf(const std::string& Id, FNpcifyVec3& Out) const;
    };

    /** A start that is not the first picture of the room: a restored state or the shot before a stored reply. */
    struct FNpcifySceneStart
    {
        std::string Place;
        /** The character sits at Place. */
        bool bSit = false;
        bool bPlayer = false;
        FNpcifyPlayerSpot Player;
        bool bShot = false;
        FNpcifyShot Shot;
    };

    /** The questions of a staged performance to a room (first-person.ts and scene-lanes.ts). */
    class FNpcifySceneSpace
    {
    public:
        using FWalk = std::vector<FNpcifyVec3>;
        using FEdgeCheck = std::function<bool(const FNpcifyVec3&, const FNpcifyVec3&)>;

        static constexpr double PassDistance = 1.1;
        static constexpr double StandDistance = 0.8;
        static constexpr double NearDistance = 0.8;

        struct FPlayerQuery
        {
            FNpcifyBodyPlace Body;
            std::string Place;
            std::string Side = "auto";
            FNpcifyPlayerSpot Current;
            /** The character looks at a thing: the player comes to its front. */
            bool bFacesThing = false;
            /** A change of the scene: no walk is necessary. */
            bool bCut = false;
            const FNpcifySceneScript::FAnchor* Anchor = nullptr;
            double Scale = 1.0;
        };

        FNpcifySceneSpace(std::shared_ptr<const FNpcifyRoomShape> InShape, std::shared_ptr<const FNpcifySceneScript> InScript)
            : Shape(std::move(InShape)), Script(std::move(InScript)) {}

        const FNpcifyRoomShape& GetShape() const { return *Shape; }
        const FNpcifySceneScript& GetScript() const { return *Script; }

        /**
         * The points of a walk, without its start: a straight line, or the walk lanes round the furniture.
         * Away refuses a part of the walk that comes too near to a person. False when there is no walk.
         */
        bool FindWalk(const FNpcifyVec3& From, const FNpcifyVec3& To, const FEdgeCheck& Away, FWalk& Out) const;
        /** The walk of the player: 0.5 m from the character when possible. */
        bool FindPlayerWalk(const FNpcifyVec3& From, const FNpcifyVec3& To, const FNpcifyVec3* Her, FWalk& Out) const;
        bool FindSeatWalk(const FNpcifyVec3& From, const FNpcifyVec3& Seat, const FNpcifyVec3& Her, FWalk& Out) const;
        FNpcifyPlayerSpot PlacePlayer(const FPlayerQuery& Query) const;
        /** The first places in a room. Throws std::exception when the room has no place for the character. */
        void FindStart(const FNpcifySceneStart& Start, double Scale, FNpcifyBodyPlace& Body, FNpcifyPlayerSpot& Player) const;

        static double HeadingTo(const FNpcifyVec3& From, const FNpcifyVec3& To);
        /** An angle in radians as the shorter way round. */
        static double ShortAngle(double Angle);
        /** Degrees between the front of a body and the direction to Point. */
        static double FacingAngle(const FNpcifyBodyPlace& Body, const FNpcifyVec3& Point);
        static double Flat(const FNpcifyVec3& A, const FNpcifyVec3& B);
        static double WalkLength(const FNpcifyVec3& From, const FWalk& Walk);
        /** An edge check that keeps Radius from each of Points. */
        static FEdgeCheck KeepsAway(FWalk Points, double Radius);

    private:
        bool SeesBody(const FNpcifyVec3& Eye, const FNpcifyBodyPlace& Body) const;
        bool FindSeat(const FPlayerQuery& Query, FNpcifyPlayerSpot& Out) const;

        std::shared_ptr<const FNpcifyRoomShape> Shape;
        std::shared_ptr<const FNpcifySceneScript> Script;
    };
}
