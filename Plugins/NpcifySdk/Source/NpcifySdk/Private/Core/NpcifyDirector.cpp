#include "Core/NpcifyDirector.h"

#include "NpcifyCameraMath.h"

#include <algorithm>
#include <cmath>

namespace Npcify
{
    using namespace CameraNumbers;

    namespace
    {
        /** The next shot does not wait longer than this for a dialogue line. */
        constexpr double ShotWaitMs = 4000.0;
        constexpr double StageStepLimit = 0.1;
        constexpr double SafeFrame = 0.9;

        /** The look point of eyes that are not near: a cut starts with it, as on the web. */
        FNpcifyVec3 FarLookPoint(const FNpcifyBodyPlace& Body)
        {
            const FNpcifyVec3 Eyes = Body.Eyes(), Chest = Body.Chest();
            return {Eyes.X, Eyes.Y * 0.6 + Chest.Y * 0.4, Eyes.Z};
        }
    }

    const std::vector<std::string>& FNpcifyDirector::ClipNames()
    {
        static const std::vector<std::string> Names = {"walk_loop", "turn_l90", "turn_r90", "turn_l180", "turn_r180", "sit_down_chair", "sit_idle_chair", "stand_up_chair", "sit_down_bed", "sit_idle_bed", "stand_up_bed"};
        return Names;
    }

    const std::vector<std::string>& FNpcifyDirector::SeatClipNames()
    {
        static const std::vector<std::string> Names(ClipNames().begin() + 5, ClipNames().end());
        return Names;
    }

    FNpcifyDirector::FNpcifyDirector(std::shared_ptr<const FNpcifySceneSpace> InSpace, double InScale, std::map<std::string, double> ClipSeconds, FEvents InEvents)
        : Space(std::move(InSpace)), Scale(InScale), Events(std::move(InEvents)),
          Actor(Space, std::move(ClipSeconds), [this](const std::string& Clip, double Fade, bool bLoop) { if (Events.PlayClip) Events.PlayClip(Clip, Fade, bLoop); })
    {
        Actor.SetMeasures(Events.Hips, Events.Lowest);
        Start({});
    }

    FNpcifyVec3 FNpcifyDirector::HerLookPoint(const FNpcifyVec3& From) const { return Actor.Now().LookPoint(From); }

    double FNpcifyDirector::HeadHeight() const
    {
        const FNpcifyBodyPlace Now = Actor.Now();
        return Now.bSit ? Now.Eyes().Y : 1.62;
    }

    void FNpcifyDirector::Start(const FNpcifySceneStart& Start)
    {
        FNpcifyBodyPlace Body;
        FNpcifyPlayerSpot First;
        Space->FindStart(Start, Scale, Body, First);
        Spot = First;
        GazeThing.clear();
        Staging.clear();
        Pending.clear();
        Received.clear();
        Started = Blocks = 0;
        LastStart = 0.0;
        bInterrupted = false;
        LookLine = 0;
        Looks.clear();
        LookStaging.clear();
        ClearLook();
        Actor.Put(Body);
        Player = std::make_unique<FNpcifyPlayerEyes>(
            std::shared_ptr<const FNpcifyRoomShape>(Space, &Space->GetShape()), Spot, FarLookPoint(Body), [this](const FNpcifyVec3& From) { return HerLookPoint(From); }, Covered);
    }

    void FNpcifyDirector::SetCovered(double Share)
    {
        Covered = Share;
        Player->SetCovered(Share);
    }

    void FNpcifyDirector::Lean(double Forward) { Player->Lean(Forward, Actor.Target().Points()); }

    FNpcifyPlayerSpot FNpcifyDirector::PlayerSpot() const
    {
        FNpcifyPlayerSpot Out = Spot;
        if (Player->WalkLeft() == 0) Out.Position = Player->Floor();
        return Out;
    }

    // --- Shots ---

    void FNpcifyDirector::PlayShots(const std::vector<FNpcifyShot>& Shots, const std::string& StagingId, bool bReset)
    {
        if (Shots.empty()) return;
        if (bReset || StagingId.empty() || StagingId != Staging)
        {
            Staging = StagingId;
            Pending.clear();
            Received.clear();
            Started = Blocks = 0;
            bInterrupted = false;
            LookLine = 0;
            Looks.clear();
            LookStaging.clear();
        }
        // The stream can send a packet again.
        std::string Key;
        for (const FNpcifyShot& Shot : Shots) Key += Shot.Key() + ";";
        if (!bInterrupted && Received.insert(Key).second) Pending.insert(Pending.end(), Shots.begin(), Shots.end());
        // A new packet does not cut a walk short.
        if (IsStill()) StartNextShot();
    }

    void FNpcifyDirector::Interrupt()
    {
        Pending.clear();
        bInterrupted = true;
    }

    void FNpcifyDirector::StartNextShot()
    {
        if (Pending.empty() || (Started > 0 && Blocks <= Started && Clock - LastStart < ShotWaitMs)) return;
        FNpcifyShotStart Log;
        Log.Shot = Pending.front();
        Log.Index = Started;
        Pending.pop_front();
        LastStart = Clock;
        ++Started;
        const FNpcifyShot& Shot = Log.Shot;
        const FNpcifySceneScript& Script = Space->GetScript();
        // A push or a blocked walk can end before the planned place.
        Spot.Position = Player->Floor();
        const FNpcifyBodyPlace Now = Actor.Now();
        const FNpcifySceneScript::FAnchor* Anchor = Script.FindUsable(Shot.Place);
        const FNpcifyBodyPlace Before = Actor.Target();
        FNpcifyBodyPlace Target = Before;
        if (Anchor)
        {
            // A look or a touch at the seat where the character sits does not get it up.
            const bool bStays = Before.bSit && Before.Anchor == Anchor->Id && Shot.Action != "stand" && Shot.Action != "walk";
            Target = Anchor->Place(Shot.Action == "sit" || bStays, Scale);
        }

        FNpcifyVec3 Thing;
        const bool bThing = Shot.Gaze != "camera" && Script.PointOf(Shot.Gaze, Thing) && FNpcifySceneSpace::Flat(Thing, Target.Position) > 0.6;
        GazeThing = bThing ? Shot.Gaze : "";

        FNpcifySceneSpace::FPlayerQuery Query;
        Query.Body = Target;
        Query.Place = Shot.Player;
        Query.Side = Shot.Side;
        Query.Current = Spot;
        Query.bFacesThing = bThing;
        Query.Anchor = Anchor;
        Query.Scale = Scale;
        FNpcifyPlayerSpot To = Space->PlacePlayer(Query);
        if (Shot.Player != "near" && Shot.Player != "seated" && FNpcifySceneSpace::Flat(To.Position, Target.Position) < FNpcifySceneSpace::NearDistance - 0.05)
        {
            // The character comes nearer than `near` only when the reply asks for it: the player steps back.
            Query.Place = "talk";
            Query.Current = To;
            Query.Anchor = nullptr;
            To = Space->PlacePlayer(Query);
        }
        const auto Face = [&](FNpcifyBodyPlace& Body) {
            if (Body.bSit || (Anchor && Anchor->Type == "touch" && Shot.Action == "touch")) return;
            Body.Heading = FNpcifySceneSpace::HeadingTo(Body.Position, bThing ? Thing : To.Position);
        };
        Face(Target);
        const bool bMoves = Target.Anchor != Before.Anchor || Target.bSit != Before.bSit || FNpcifySceneSpace::Flat(Target.Position, Now.Position) > 0.05;
        if (bMoves && Anchor && !Actor.PlanMove(Target, {Spot.Position, To.Position}))
        {
            // Nobody jumps in a room: the character stays and turns.
            Log.bRefused = true;
            Target = Before;
            Target.Position = Now.Position;
            Face(Target);
            Query.Body = Target;
            Query.Place = Shot.Player;
            Query.Current = Spot;
            Query.Anchor = nullptr;
            Query.Scale = 1.0;
            To = Space->PlacePlayer(Query);
            Face(Target);
        }
        Log.WalkPoints = static_cast<size_t>(std::count_if(Actor.Tasks().begin(), Actor.Tasks().end(), [](const FNpcifySceneBody::FTask& Task) { return Task.Kind == FNpcifySceneBody::EKind::Walk; }));
        if (!Target.bSit)
        {
            if (!bMoves || Log.bRefused) Actor.Turn(Target);
            else Actor.FaceAtEnd(Target.Heading);
        }

        FNpcifySceneSpace::FWalk Walk;
        Log.Player = To;
        if (FNpcifySceneSpace::Flat(To.Position, Spot.Position) > 0.05)
        {
            const bool bFound = To.Seat.empty() ? Space->FindPlayerWalk(Spot.Position, To.Position, &Target.Position, Walk)
                                                : Space->FindSeatWalk(Spot.Position, To.Position, Target.Position, Walk);
            if (!bFound)
            {
                Log.bPlayerRefused = true;
                To = Spot;
            }
        }
        Player->Walk(Walk, To.Eye);
        Spot = To;
        Log.PlayerWalkPoints = Walk.size();
        Log.Facing = FNpcifySceneSpace::FacingAngle(Target, To.Position);

        FNpcifyVec3 Viewed;
        FNpcifyPlayerEyes::FView View;
        View.Target = [this](const FNpcifyVec3& From) { return HerLookPoint(From); };
        // The place where the character stands is the character: the eyes do not look at its waist.
        if (Shot.Look != "her" && Script.PointOf(Shot.Look, Viewed) && FNpcifySceneSpace::Flat(Viewed, Target.Position) > 0.6)
        {
            View.Target = [Viewed](const FNpcifyVec3&) { return Viewed; };
        }
        View.TurnSeconds = Shot.Transition == ENpcifyShotTransition::Turn ? Shot.Seconds : 0.0;
        View.PushSeconds = Shot.Transition == ENpcifyShotTransition::Push ? Shot.Seconds : 0.0;
        View.bHold = Shot.Transition == ENpcifyShotTransition::Hold && Walk.empty();
        Player->Aim(std::move(View));
        if (Events.ShotStarted) Events.ShotStarted(Log);
    }

    bool FNpcifyDirector::FaceInFrame(double Aspect) const
    {
        const FNpcifyEyeView View = Player->GetView();
        FNpcifyVec3 Right, Up, Back;
        View.Axes(Right, Up, Back);
        const double Bottom = -1.0 + 2.0 * Clamp(Finite(Covered, 0.0), 0.0, 0.7);
        const double Low = Bottom + (1.0 - SafeFrame) * (1.0 - Bottom) / 2.0;
        const FNpcifyBodyPlace Now = Actor.Now();
        for (const FNpcifyVec3& Point : {Now.Eyes(), Now.Chin()})
        {
            const FNpcifyVec3 Way = Point - View.Position;
            const double Depth = -FNpcifyVec3::Dot(Way, Back);
            if (Depth <= 0.05) return false;
            const double X = FNpcifyVec3::Dot(Way, Right) / (Depth * HalfTangent() * Aspect);
            const double Y = FNpcifyVec3::Dot(Way, Up) / (Depth * HalfTangent());
            if (std::fabs(X) > SafeFrame || Y > SafeFrame || Y < Low) return false;
        }
        return true;
    }

    FNpcifyPlayerEyes::FPartner FNpcifyDirector::Partner() const
    {
        return {Actor.Now().Position, Actor.WalkSeconds(), Actor.WalkMetres() > 1.0 ? FNpcifySceneSpace::PassDistance : FNpcifySceneSpace::StandDistance};
    }

    FNpcifyVec3 FNpcifyDirector::EyesIn(double Seconds) const
    {
        // The walk of the player itself, on a copy. The character stays for this short time.
        FNpcifyPlayerEyes Later = *Player;
        const FNpcifyPlayerEyes::FPartner Now = Partner();
        for (double Left = Clamp(Finite(Seconds, 0.0), 0.0, 0.5); Left > 1e-4; Left -= StageStepLimit) Later.Update(std::min(Left, StageStepLimit), Now);
        return Later.GetView().Position;
    }

    void FNpcifyDirector::Update(double DeltaSeconds, double Aspect)
    {
        const double Real = std::max(Finite(DeltaSeconds, 0.0), 0.0);
        const double Delta = std::min(Real, StageStepLimit);
        Clock += Real * 1000.0;
        Actor.Update(Delta);
        Player->Update(Delta, Partner());
        UpdateLook();
        // A hold keeps the view only while it shows the face.
        if (Player->IsHolding() && !FaceInFrame(Clamp(Finite(Aspect, 1.0), 0.1, 10.0))) Player->ReleaseHold();
        const bool bLooksAway = bLook && Active.Level == ENpcifyLookLevel::Body && Active.Target != "player";
        if (!bLooksAway && !Actor.Target().bSit && GazeThing.empty() && IsStill() && FNpcifySceneSpace::FacingAngle(Actor.Target(), Player->Floor()) > 20.0)
        {
            // The player went round the character: it faces the player again.
            FNpcifyBodyPlace Body = Actor.Target();
            Body.Heading = FNpcifySceneSpace::HeadingTo(Body.Position, Player->Floor());
            Actor.Turn(Body);
        }
        if (!Pending.empty() && IsStill()) StartNextShot();
    }

    // --- Looks ---

    void FNpcifyDirector::ClearLook()
    {
        bLook = false;
        bBodyLookWaits = false;
        Layer.Clear();
    }

    void FNpcifyDirector::PlayLooks(const std::vector<FNpcifyLook>& InLooks, const std::string& StagingId, bool bReset)
    {
        if (bReset)
        {
            LookLine = 0;
            Looks.clear();
            LookStaging.clear();
            ClearLook();
        }
        if (StagingId != LookStaging)
        {
            LookStaging = StagingId;
            Looks.clear();
        }
        for (const FNpcifyLook& Look : InLooks) Looks[Look.Line] = Look;
        // A look for a line that already started.
        const auto Late = std::find_if(InLooks.begin(), InLooks.end(), [this](const FNpcifyLook& Look) { return LookLine > 0 && Look.Line == LookLine; });
        if (Late != InLooks.end()) StartLook(*Late);
    }

    void FNpcifyDirector::SpeechStarted()
    {
        LookLine = ++Blocks;
        const auto Look = Looks.find(LookLine);
        if (Look != Looks.end()) StartLook(Look->second);
        else if (LookLine == 1) ClearLook();
    }

    void FNpcifyDirector::StartLook(const FNpcifyLook& Look)
    {
        FNpcifyVec3 Point;
        Active = Look;
        bLook = true;
        bBodyLookWaits = Look.Level == ENpcifyLookLevel::Body && Look.Target != "up" && Look.Target != "down" && LookPoint(Look, Point);
    }

    bool FNpcifyDirector::LookPoint(const FNpcifyLook& Look, FNpcifyVec3& Out) const
    {
        const FNpcifyBodyPlace Now = Actor.Now();
        const auto Ahead = [&](double Angle, double Far, double Height) {
            return FNpcifyVec3(Now.Position.X + std::sin(Angle) * Far, Height, Now.Position.Z + std::cos(Angle) * Far);
        };
        if (Look.Target == "player") Out = Player->Position();
        else if (Look.Target == "down") Out = Ahead(Now.Heading, 1.2, 0.1);
        else if (Look.Target == "up") Out = Ahead(Now.Heading, 2.0, HeadHeight() + 1.2);
        else if (Look.Target == "away")
        {
            const double ToPlayer = FNpcifySceneSpace::ShortAngle(FNpcifySceneSpace::HeadingTo(Now.Position, Player->Position()) - Now.Heading);
            Out = Ahead(Now.Heading + (ToPlayer < 0.0 ? 75.0 : -75.0) / DegreesOfRadian, 2.0, HeadHeight() - 0.1);
        }
        else return Space->GetScript().PointOf(Look.Target, Out);
        return true;
    }

    void FNpcifyDirector::UpdateLook()
    {
        const bool bMoving = !Actor.Tasks().empty();
        const FNpcifyBodyPlace Now = Actor.Now();
        FNpcifyVec3 Point;
        Layer.Suspend(bMoving);
        if (bBodyLookWaits && !bMoving)
        {
            bBodyLookWaits = false;
            if (!Actor.Target().bSit && LookPoint(Active, Point))
            {
                FNpcifyBodyPlace Body = Actor.Target();
                Body.Heading = FNpcifySceneSpace::HeadingTo(Now.Position, Point);
                Actor.Turn(Body);
            }
        }
        if (!bLook || Active.Level == ENpcifyLookLevel::Eyes || !LookPoint(Active, Point))
        {
            Layer.Clear();
            return;
        }
        const double Yaw = FNpcifySceneSpace::ShortAngle(FNpcifySceneSpace::HeadingTo(Now.Position, Point) - Now.Heading) * DegreesOfRadian;
        const double Pitch = -std::atan2(Point.Y - HeadHeight(), FNpcifySceneSpace::Flat(Point, Now.Position)) * DegreesOfRadian;
        const bool bChest = Active.Level == ENpcifyLookLevel::Chest || (Active.Level == ENpcifyLookLevel::Body && (Active.Target == "up" || Active.Target == "down"));
        Layer.Set(Yaw, Pitch, bChest);
    }

    FNpcifyVec3 FNpcifyDirector::GazePoint() const
    {
        FNpcifyVec3 Out;
        if (bLook && LookPoint(Active, Out)) return Out;
        if (!GazeThing.empty() && Space->GetScript().PointOf(GazeThing, Out)) return Out;
        return Player->Position();
    }
}
