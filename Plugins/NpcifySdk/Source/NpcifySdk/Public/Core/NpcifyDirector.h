#pragma once

#include "Core/NpcifyDirectorScene.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace Npcify
{
    /** The eyes of the player that a reply moves (PlayerEyes of shot-camera.ts). */
    class FNpcifyPlayerEyes
    {
    public:
        /** A point in the room for eyes at the given place. */
        using FTarget = std::function<FNpcifyVec3(const FNpcifyVec3& Eye)>;

        struct FView
        {
            /** Empty: the eyes keep their view. */
            FTarget Target;
            double TurnSeconds = 0.0;
            double PushSeconds = 0.0;
            bool bHold = false;
        };
        /** The character after the step of a frame. */
        struct FPartner
        {
            FNpcifyVec3 Position;
            double SecondsLeft = 0.0;
            double Clearance = 0.0;
        };

        /** First: the point of the first view. Then the eyes lead to Target. */
        FNpcifyPlayerEyes(std::shared_ptr<const FNpcifyRoomShape> InShape, const FNpcifyPlayerSpot& Spot, const FNpcifyVec3& First, FTarget Target, double Covered);

        void SetCovered(double Share);
        /** Walks through Points (floor points) and ends with the eyes at Eye metres. */
        void Walk(const std::vector<FNpcifyVec3>& Points, double Eye);
        void Aim(FView InView);
        void ReleaseHold() { View.bHold = false; }
        void Update(double Delta, const FPartner& Partner);

        void Drag(double DX, double DY, double ViewHeight);
        /** Leans along the view, metres; not during a walk. */
        void Lean(double Forward, const std::array<FNpcifyVec3, 7>& Body);
        void Recenter(bool bAnimate);
        /** The player's own view of a restored state. */
        void Restore(double InYaw, double InPitch);

        /** The turn of the phone in this frame, before Update(). A larger one than a tremor stops the lead of the shot. */
        void SetDevice(const FNpcifyDeviceTurn& Turn);
        /** The turn of the phone is zero now, and the view does not move. */
        void AbsorbDevice();

        FNpcifyEyeView GetView() const;
        /** The eyes without the lean. */
        const FNpcifyVec3& Position() const { return Eye; }
        FNpcifyVec3 Floor() const { return {Eye.X, 0.0, Eye.Z}; }
        size_t WalkLeft() const { return Path.size(); }
        bool IsHolding() const { return View.bHold; }
        /** The walk, the turn and the push are over. */
        bool IsSettled() const;
        bool IsAway() const { return bFree || Offset.Length() > 0.01 || std::max(std::fabs(Device.Yaw), std::fabs(Device.Pitch)) > FNpcifyDeviceLook::AwayDegrees; }

    private:
        FNpcifyEyeView Look(const FNpcifyVec3& At) const;
        bool Goal(FNpcifyEyeView& Out) const;
        bool IsTurned() const;
        bool IsFree(const FNpcifyVec3& Floor) const { return Shape->EyesFree({Floor.X, Eye.Y, Floor.Z}); }
        void Step(double Delta, const FPartner& Partner);
        /** The place of a step that the character is too near to. False: the step is good. */
        bool Avoid(const FNpcifyVec3& Next, const FPartner& Partner, double Limit, FNpcifyVec3& Out);
        void Push(double Delta, const FPartner& Partner);

        std::shared_ptr<const FNpcifyRoomShape> Shape;
        FNpcifyVec3 Eye;
        FNpcifyVec3 Offset;
        double EyeGoal = 0.0;
        /** Without the turn of the phone. */
        double Yaw = 0.0;
        double Pitch = 0.0;
        FNpcifyDeviceTurn Device;
        FNpcifyDeviceTurn DeviceAtAim;
        double Bottom = -1.0;
        std::vector<FNpcifyVec3> Path;
        FView View;
        double TurnSpeed = 0.0;
        double PushLeft = 0.0;
        double PushSpeed = 0.0;
        /** The player turned the eyes: they do not lead until the next shot. */
        bool bFree = false;
        double Blocked = 0.0;
        double Slide = 0.0;
        double Back = -1.0;
        FNpcifyVec3 BackOffset;
        double BackYaw = 0.0;
        double BackPitch = 0.0;
    };

    /** The body of the character in a room: its root, and its walks and turns (SceneBody of scene-body.ts). */
    class FNpcifySceneBody
    {
    public:
        /** Plays a clip of the scene on the body. An empty name gives the body back to the idle clip. */
        using FPlayClip = std::function<void(const std::string& Clip, double Fade, bool bLoop)>;
        /** Measures the body as it is now, in its own frame (feet at zero, front along +Z). False: there is no body. */
        using FMeasure = std::function<bool(FNpcifyVec3& Out)>;

        enum class EKind
        {
            Walk,
            Turn,
            Sit,
            /** The last centimetres to the top of a seat. */
            Settle,
            StandUp,
        };
        struct FTask
        {
            EKind Kind = EKind::Turn;
            FNpcifyVec3 To;
            double Heading = 0.0;
            bool bStarted = false;
            /** Sit: at the seat at once. */
            bool bDirect = false;
            /** Settle: how far the body goes up. */
            double Rise = 0.0;
            std::string Clip;
            double ClipYaw = 0.0;
            double From = 0.0;
            double Until = 0.0;
        };

        FNpcifySceneBody(std::shared_ptr<const FNpcifySceneSpace> InSpace, std::map<std::string, double> InClipSeconds, FPlayClip InPlay)
            : Space(std::move(InSpace)), ClipSeconds(std::move(InClipSeconds)), Play(std::move(InPlay)) {}

        /** Hips: the hips. Lowest: Y is the lowest point of the body that sits. */
        void SetMeasures(FMeasure Hips, FMeasure Lowest);
        void Put(const FNpcifyBodyPlace& Place);
        /** The clips that can play now. A turn without its clip is a turn of the root. */
        void SetClipSeconds(std::map<std::string, double> Seconds) { ClipSeconds = std::move(Seconds); }
        /** Plans a walk to Target that keeps away from Players. False: no walk goes there, and the body stays. */
        bool PlanMove(const FNpcifyBodyPlace& Target, const std::vector<FNpcifyVec3>& Players);
        /** A standing body stays where it is and turns on the spot. */
        void Turn(const FNpcifyBodyPlace& Target);
        /** The heading at the end of the planned move. */
        void FaceAtEnd(double Heading);
        void Update(double Delta);

        /** Where the body is, or where its move ends. */
        const FNpcifyBodyPlace& Target() const { return Goal; }
        /** Where the body is now. */
        FNpcifyBodyPlace Now() const;
        /** The height of the feet of the clips over the floor: a few centimetres on a seat. */
        double Lift() const { return Up; }
        double WalkMetres() const;
        double WalkSeconds() const;
        const std::deque<FTask>& Tasks() const { return Queue; }

    private:
        void UpdateWalk(FTask& Task, double Delta);
        void UpdateTurn(FTask& Task, double Delta);
        void UpdateSit(FTask& Task);
        void UpdateSettle(FTask& Task, double Delta);
        void UpdateStandUp(FTask& Task);
        /** The seconds of a clip that joins the next one. 0 when the clip is not there. */
        double JoinSeconds(const std::string& Clip) const;
        std::string SeatClip(const char* Name, const FNpcifySceneScript::FAnchor* Seat) const;
        const FNpcifySceneScript::FAnchor* GoalSeat() const { return Space->GetScript().FindUsable(Goal.Anchor); }
        void SitAt();
        /** How far a body on its seat goes up. 0 while nothing measures it. */
        double RiseAt();
        void Next();

        std::shared_ptr<const FNpcifySceneSpace> Space;
        std::map<std::string, double> ClipSeconds;
        FPlayClip Play;
        FNpcifyBodyPlace Goal;
        FNpcifyVec3 Root;
        double Heading = 0.0;
        double Up = 0.0;
        /** The body sits, and nothing measured it yet: its clips still load. */
        bool bUnmeasured = false;
        /** The seat that the body leaves. */
        std::string Left;
        std::deque<FTask> Queue;
        FMeasure MeasureHips;
        FMeasure MeasureLowest;
        double Clock = 0.0;
    };

    /** The turn of the head and the upper body on top of the clips (LookLayer of scene-look.ts). */
    class FNpcifyLookLayer
    {
    public:
        /** spine, chest, upperChest, neck and head. */
        static constexpr size_t BoneCount = 5;
        static const char* BoneName(size_t Bone);

        void Set(double InYaw, double InPitch, bool bChest);
        void Clear() { GoalYaw = GoalPitch = 0.0; }
        void Suspend(bool bOn) { WeightGoal = bOn ? 0.0 : 1.0; }
        void Update(double Delta);

        /** Degrees: the yaw is positive to the character's left, the pitch is positive down. */
        double GetYaw() const { return Yaw; }
        double GetPitch() const { return Pitch; }
        double GetWeight() const { return Weight; }
        /** The part of the turn for each bone of the model (0 for a bone that it does not have). */
        std::array<double, BoneCount> Shares(const std::array<bool, BoneCount>& Present) const;

    private:
        double Yaw = 0.0;
        double Pitch = 0.0;
        double Chest = 0.0;
        double Weight = 1.0;
        double GoalYaw = 0.0;
        double GoalPitch = 0.0;
        double GoalChest = 0.0;
        double WeightGoal = 1.0;
    };

    /** What a shot did when it started. */
    struct FNpcifyShotStart
    {
        /** The number of the shot in its reply, from 0. */
        int Index = 0;
        FNpcifyShot Shot;
        /** No walk reaches the place: the character stays and turns. */
        bool bRefused = false;
        size_t WalkPoints = 0;
        FNpcifyPlayerSpot Player;
        size_t PlayerWalkPoints = 0;
        /** No walk reaches the place of the player: the player stays. */
        bool bPlayerRefused = false;
        /** Degrees between the front of the character and the player when both have arrived. */
        double Facing = 0.0;
    };

    /**
     * The staged performance of a room (SceneStage of scene-stage.ts in director mode). A reply gives shots
     * and looks; the character and the player walk and turn, and they never jump in a room.
     */
    class FNpcifyDirector
    {
    public:
        struct FEvents
        {
            FNpcifySceneBody::FPlayClip PlayClip;
            std::function<void(const FNpcifyShotStart&)> ShotStarted;
            /** See FNpcifySceneBody::SetMeasures. */
            FNpcifySceneBody::FMeasure Hips;
            FNpcifySceneBody::FMeasure Lowest;
        };

        /** The clips of the body, without the folder and the type of their files. */
        static const std::vector<std::string>& ClipNames();
        /** The clips without which the character does not sit. */
        static const std::vector<std::string>& SeatClipNames();

        /** ClipSeconds: the length of each clip. Scale: see FNpcifyRoomPlaces::Find. */
        FNpcifyDirector(std::shared_ptr<const FNpcifySceneSpace> InSpace, double InScale, std::map<std::string, double> ClipSeconds, FEvents InEvents);
        FNpcifyDirector(const FNpcifyDirector&) = delete;
        FNpcifyDirector& operator=(const FNpcifyDirector&) = delete;

        /** Puts the character and the player at their places at once. Throws std::exception when there is no place. */
        void Start(const FNpcifySceneStart& Start);

        /** The first shot of a reply starts at once, each other one with a dialogue line or after 4 seconds. */
        void PlayShots(const std::vector<FNpcifyShot>& Shots, const std::string& StagingId, bool bReset = false);
        void PlayLooks(const std::vector<FNpcifyLook>& Looks, const std::string& StagingId, bool bReset = false);
        /** A dialogue line of the reply started. */
        void SpeechStarted();
        /** The shots that did not start are dropped. A move that runs goes to its end. */
        void Interrupt();
        /** One frame. Aspect: width over height of the picture. */
        void Update(double Delta, double Aspect);

        void SetClipSeconds(std::map<std::string, double> Seconds) { Actor.SetClipSeconds(std::move(Seconds)); }
        /** Another body: the eyes get its height with the next shot. */
        void SetScale(double InScale) { Scale = InScale; }
        void SetCovered(double Share);
        void Lean(double Forward);

        FNpcifyPlayerEyes& Eyes() { return *Player; }
        const FNpcifyPlayerEyes& Eyes() const { return *Player; }
        const FNpcifySceneBody& Body() const { return Actor; }
        FNpcifyLookLayer& LookLayer() { return Layer; }
        const FNpcifyLookLayer& LookLayer() const { return Layer; }
        /** Where the eyes of the character look, in the room. */
        FNpcifyVec3 GazePoint() const;
        FNpcifyPlayerEyes::FPartner Partner() const;
        /** The eyes of the character: their height for a look. */
        double HeadHeight() const;
        /** The place of the player for a stored state. */
        FNpcifyPlayerSpot PlayerSpot() const;
        size_t PendingShots() const { return Pending.size(); }

        /** Where the eyes of the player will be, for a picture that takes some time to draw. Nothing moves. */
        FNpcifyVec3 EyesIn(double Seconds) const;

    private:
        void StartNextShot();
        bool FaceInFrame(double Aspect) const;
        bool IsStill() const { return Actor.Tasks().empty() && Player->IsSettled(); }
        /** The point between the eyes and the chest that the player looks at. */
        FNpcifyVec3 HerLookPoint(const FNpcifyVec3& From) const;

        void StartLook(const FNpcifyLook& Look);
        bool LookPoint(const FNpcifyLook& Look, FNpcifyVec3& Out) const;
        void UpdateLook();
        void ClearLook();

        std::shared_ptr<const FNpcifySceneSpace> Space;
        double Scale = 1.0;
        FEvents Events;
        FNpcifySceneBody Actor;
        std::unique_ptr<FNpcifyPlayerEyes> Player;
        FNpcifyPlayerSpot Spot;
        double Covered = 0.0;
        /** A thing that the character looks at. */
        std::string GazeThing;
        /** Milliseconds. */
        double Clock = 0.0;

        // The shots of the reply (ShotQueue of shot-queue.ts).
        std::string Staging;
        std::deque<FNpcifyShot> Pending;
        std::set<std::string> Received;
        int Started = 0;
        int Blocks = 0;
        double LastStart = 0.0;
        bool bInterrupted = false;

        // The looks of the reply (LookDirector of scene-look.ts).
        FNpcifyLookLayer Layer;
        std::map<int, FNpcifyLook> Looks;
        std::string LookStaging;
        int LookLine = 0;
        bool bLook = false;
        FNpcifyLook Active;
        bool bBodyLookWaits = false;
    };
}
