#include "Core/NpcifyDirectorScene.h"

#include "NpcifyCameraMath.h"

#include "Core/NpcifyJson.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <stdexcept>

namespace Npcify
{
    using namespace CameraNumbers;

    namespace
    {
        using FValue = FNpcifyMsgPackValue;

        constexpr double KeepBand = 0.25;
        constexpr double SeatedEye = 1.15;

        const FValue* FindSet(const FValue& From, const char* Key)
        {
            const FValue* Found = From.IsMap() ? From.FindField(Key) : nullptr;
            return Found && !Found->IsNull() ? Found : nullptr;
        }

        std::string TextOf(const FValue& From, const char* Key, const std::string& Default = "")
        {
            const FValue* Found = FindSet(From, Key);
            return Found && Found->IsString() ? Found->StringValue : Default;
        }

        const std::vector<FValue>& ListOf(const FValue& From, const char* Key)
        {
            static const std::vector<FValue> None;
            const FValue* Found = FindSet(From, Key);
            return Found && Found->IsArray() ? Found->ArrayValue : None;
        }

        double NumberOf(const FValue& Value)
        {
            const double Out = Value.AsDouble(std::numeric_limits<double>::quiet_NaN());
            if (!Value.IsNumber() || !std::isfinite(Out) || std::fabs(Out) > 1.0e5) throw std::runtime_error("a number is out of its range");
            return Out;
        }

        double NumberOf(const FValue& From, const char* Key, double Default)
        {
            const FValue* Found = FindSet(From, Key);
            return Found ? NumberOf(*Found) : Default;
        }

        /** [x, z] or [x, y, z]. */
        FNpcifyVec3 FloorPoint(const FValue& From, const char* Key)
        {
            const std::vector<FValue>& Values = ListOf(From, Key);
            if (Values.size() < 2) throw std::runtime_error("a floor point has fewer than 2 numbers");
            return {NumberOf(Values[0]), 0.0, NumberOf(Values[Values.size() > 2 ? 2 : 1])};
        }

        /** Runs Read for each entry of a list; an entry that throws is left out. */
        template <typename TRead>
        void Each(const std::vector<FValue>& Items, TRead Read)
        {
            const size_t Count = std::min(Items.size(), FNpcifySceneScript::MaxItems);
            for (size_t I = 0; I < Count; ++I)
            {
                try
                {
                    Read(Items[I]);
                }
                catch (const std::exception&)
                {
                    continue;
                }
            }
        }

        bool IsSeat(const std::string& Name)
        {
            std::string Lower = Name;
            std::transform(Lower.begin(), Lower.end(), Lower.begin(), [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
            for (const char* Word : {"chair", "bench", "sofa", "stool", "seat", "couch"})
            {
                if (Lower.find(Word) != std::string::npos) return true;
            }
            return false;
        }

        double SegmentDistance(const FNpcifyVec3& A, const FNpcifyVec3& B, const FNpcifyVec3& P)
        {
            const double Dx = B.X - A.X, Dz = B.Z - A.Z;
            const double Length = Dx * Dx + Dz * Dz;
            const double T = Length > 0.0 ? Clamp(((P.X - A.X) * Dx + (P.Z - A.Z) * Dz) / Length, 0.0, 1.0) : 0.0;
            return std::hypot(A.X + Dx * T - P.X, A.Z + Dz * T - P.Z);
        }

        FNpcifyVec3 Around(const FNpcifyVec3& Center, double Angle, double Reach)
        {
            return {Center.X + std::sin(Angle) * Reach, 0.0, Center.Z + std::cos(Angle) * Reach};
        }
    }

    // --- The reply ---

    bool FNpcifyShot::Read(const FValue& Value, FNpcifyShot& Out)
    {
        Out = FNpcifyShot();
        Out.Place = TextOf(Value, "place");
        Out.Action = TextOf(Value, "action");
        const std::string Actions[] = {"stand", "walk", "sit", "touch", "look"};
        if (Out.Place.empty() || std::find(std::begin(Actions), std::end(Actions), Out.Action) == std::end(Actions)) return false;
        Out.Gaze = TextOf(Value, "gaze", "player");
        Out.Look = TextOf(Value, "look", "her");
        Out.Player = TextOf(Value, "player", "stay");
        const std::string Framing = TextOf(Value, "framing");
        if (Out.Player == "facing") Out.Player = "talk";
        else if (Out.Player == "stay" && TextOf(Value, "look", "\n") == "\n" && !Framing.empty() && Framing != "preset")
        {
            // An older shot named the view by a framing: the player keeps the distance that the framing had.
            static const std::map<std::string, std::string> Distances = {
                {"close", "near"}, {"medium", "talk"}, {"over_shoulder", "talk"}, {"two_shot", "talk"}, {"full", "far"}, {"wide", "far"}, {"back", "far"}};
            const auto Old = Distances.find(Framing);
            if (Old != Distances.end()) Out.Player = Old->second;
        }
        const std::string Side = TextOf(Value, "side");
        Out.Side = Side == "left" || Side == "right" ? Side : "auto";
        const std::string Transition = TextOf(Value, "transition");
        Out.Transition = Transition == "turn" ? ENpcifyShotTransition::Turn
            : Transition == "push" || Transition == "dolly" ? ENpcifyShotTransition::Push
            : Transition == "hold" ? ENpcifyShotTransition::Hold
                                   : ENpcifyShotTransition::Move;
        if (Out.Transition == ENpcifyShotTransition::Turn || Out.Transition == ENpcifyShotTransition::Push)
        {
            const FValue* Seconds = FindSet(Value, "seconds");
            Out.Seconds = Clamp(Seconds && Seconds->IsNumber() ? Finite(Seconds->AsDouble(), 0.0) : 0.0, 0.4, 3.0);
        }
        return true;
    }

    std::string FNpcifyShot::Key() const
    {
        std::string Out;
        for (const std::string& Part : {Place, Action, Gaze, Player, Look, Side, std::to_string(static_cast<int>(Transition)), std::to_string(Seconds)})
        {
            Out += std::to_string(Part.size()) + ":" + Part;
        }
        return Out;
    }

    bool FNpcifyLook::Read(const FValue& Value, FNpcifyLook& Out)
    {
        Out = FNpcifyLook();
        const FValue* Line = FindSet(Value, "line");
        const double At = Line && Line->IsNumber() ? Finite(Line->AsDouble(), 0.0) : 0.0;
        const std::string Level = TextOf(Value, "level");
        Out.Target = TextOf(Value, "target");
        if (At < 1.0 || At > 1.0e6 || Out.Target.empty()) return false;
        Out.Line = static_cast<int>(At);
        if (Level == "eyes") Out.Level = ENpcifyLookLevel::Eyes;
        else if (Level == "head") Out.Level = ENpcifyLookLevel::Head;
        else if (Level == "chest") Out.Level = ENpcifyLookLevel::Chest;
        else if (Level == "body") Out.Level = ENpcifyLookLevel::Body;
        else return false;
        return true;
    }

    // --- The room ---

    std::array<FNpcifyVec3, 7> FNpcifyBodyPlace::Points() const
    {
        const double X = Position.X, Z = Position.Z;
        if (!bSit) return {FNpcifyVec3(X, 1.78, Z), Eyes(), Chin(), Chest(), {X, 0.95, Z}, {X, 0.5, Z}, {X, 0.06, Z}};
        const double Fx = std::sin(Heading), Fz = std::cos(Heading);
        return {FNpcifyVec3(X - Fx * 0.05, Hips + 0.86, Z - Fz * 0.05), Eyes(), Chin(), Chest(), {X, Hips + 0.05, Z}, {X + Fx * 0.42, Hips + 0.08, Z + Fz * 0.42}, {X + Fx * 0.5, 0.06, Z + Fz * 0.5}};
    }

    FNpcifyVec3 FNpcifyBodyPlace::LookPoint(const FNpcifyVec3& From) const
    {
        // Nearer than 1.4 m the look goes up to the eyes of the character.
        const double Share = 0.6 + 0.4 * Clamp((1.4 - FNpcifySceneSpace::Flat(Position, From)) / 0.8, 0.0, 1.0);
        return {Position.X, Eyes().Y * Share + Chest().Y * (1.0 - Share), Position.Z};
    }

    FNpcifyBodyPlace FNpcifySceneScript::FAnchor::Place(bool bSit, double Scale) const
    {
        if (bSit && bSeat && (Scale == 0.0 || (Scale >= MinScale && Scale <= MaxScale))) return {Id, Floor, SeatHeading, true, SeatTop - Sink};
        return {Id, bStand && Type != "spot" ? Stand : Floor, Heading};
    }

    void FNpcifySceneScript::CloseSeats()
    {
        for (FAnchor& Anchor : Anchors) Anchor.bSeat = false;
    }

    FNpcifySceneScript FNpcifySceneScript::Parse(const std::string& Json, const FNpcifyRoomManifest& Manifest)
    {
        const FValue Root = FNpcifyJson::Parse(Json);
        FNpcifySceneScript Out;
        Out.bSpawn = Manifest.bSpawn;
        Out.SpawnPlayer = Manifest.PlayerStart();
        Out.SpawnCharacter = Manifest.SpawnCharacter;
        Each(ListOf(Root, "objects"), [&Out](const FValue& Item) {
            FThing Thing;
            Thing.Id = TextOf(Item, "id");
            Thing.Category = TextOf(Item, "category");
            Thing.Floor = FloorPoint(Item, "position");
            const std::vector<FValue>& Size = ListOf(Item, "size");
            if (Size.size() < 3) return;
            Thing.Size = {NumberOf(Size[0]), NumberOf(Size[1]), NumberOf(Size[2])};
            Thing.Elevation = NumberOf(Item, "elevation", 0.0);
            Out.Things.push_back(std::move(Thing));
        });
        Each(ListOf(Root, "anchors"), [&Out](const FValue& Item) {
            FAnchor Anchor;
            Anchor.Id = TextOf(Item, "id");
            Anchor.Type = TextOf(Item, "type");
            Anchor.Floor = FloorPoint(Item, "position");
            Anchor.SeatHeading = NumberOf(Item, "heading", 0.0);
            Anchor.Heading = NumberOf(Item, "standHeading", Anchor.SeatHeading);
            const FValue* Contact = FindSet(Item, "contact");
            Anchor.bSeat = Anchor.Type == "sit" && Contact && Contact->IsNumber() && Contact->AsDouble() <= 0.0 && !ListOf(Item, "entries").empty();
            if (const std::vector<FValue>& Scales = ListOf(Item, "bodyScale"); Scales.size() == 2)
            {
                Anchor.MinScale = NumberOf(Scales[0]);
                Anchor.MaxScale = NumberOf(Scales[1]);
            }
            const std::vector<FValue>& At = ListOf(Item, "position");
            Anchor.bSeatTop = At.size() == 3;
            if (Anchor.bSeatTop) Anchor.SeatTop = NumberOf(At[1]);
            Anchor.Sink = NumberOf(Item, "sink", 0.0);
            Anchor.bBed = TextOf(Item, "seat") == "bed";
            if (FindSet(Item, "stand"))
            {
                Anchor.bStand = true;
                Anchor.Stand = FloorPoint(Item, "stand");
            }
            const FValue* Staging = FindSet(Item, "staging");
            const FValue* Body = Staging ? FindSet(*Staging, "body") : nullptr;
            const FValue* Player = Staging ? FindSet(*Staging, "player") : nullptr;
            if (Body && Player && ListOf(*Body, "position").size() >= 2 && ListOf(*Player, "position").size() >= 2)
            {
                Anchor.bStaged = true;
                Anchor.StagedBody = FloorPoint(*Body, "position");
                Anchor.StagedPlayer = FloorPoint(*Player, "position");
            }
            Out.Anchors.push_back(std::move(Anchor));
        });
        if (const FValue* Lanes = FindSet(Root, "lanes"))
        {
            Out.bLanes = true;
            std::map<std::string, size_t> Index;
            Each(ListOf(*Lanes, "nodes"), [&](const FValue& Item) {
                const FLaneNode Node{TextOf(Item, "id"), FloorPoint(Item, "position")};
                Index[Node.Id] = Out.Nodes.size();
                Out.Nodes.push_back(Node);
            });
            Each(ListOf(*Lanes, "edges"), [&](const FValue& Item) {
                if (!Item.IsArray() || Item.ArrayValue.size() < 3) return;
                const auto A = Index.find(Item.ArrayValue[0].AsString()), B = Index.find(Item.ArrayValue[1].AsString());
                const double Length = NumberOf(Item.ArrayValue[2]);
                if (A != Index.end() && B != Index.end() && Length >= 0.0) Out.Edges.push_back({A->second, B->second, Length});
            });
        }
        return Out;
    }

    const FNpcifySceneScript::FAnchor* FNpcifySceneScript::FindUsable(const std::string& Id) const
    {
        for (const FAnchor& Anchor : Anchors)
        {
            if (Anchor.Id == Id && Anchor.IsUsable()) return &Anchor;
        }
        return nullptr;
    }

    bool FNpcifySceneScript::PointOf(const std::string& Id, FNpcifyVec3& Out) const
    {
        for (const FThing& Thing : Things)
        {
            if (Thing.Id != Id) continue;
            Out = {Thing.Floor.X, Thing.Elevation + Thing.Size.Y / 2.0, Thing.Floor.Z};
            return true;
        }
        for (const FAnchor& Anchor : Anchors)
        {
            if (Anchor.Id != Id) continue;
            Out = {Anchor.Floor.X, 1.0, Anchor.Floor.Z};
            return true;
        }
        return false;
    }

    // --- Walks ---

    double FNpcifySceneSpace::HeadingTo(const FNpcifyVec3& From, const FNpcifyVec3& To) { return std::atan2(To.X - From.X, To.Z - From.Z); }

    double FNpcifySceneSpace::ShortAngle(double Angle)
    {
        double Out = std::fmod(Finite(Angle, 0.0), 2.0 * FNpcifyRotationMath::Pi);
        if (Out > FNpcifyRotationMath::Pi) Out -= 2.0 * FNpcifyRotationMath::Pi;
        if (Out < -FNpcifyRotationMath::Pi) Out += 2.0 * FNpcifyRotationMath::Pi;
        return Out;
    }

    double FNpcifySceneSpace::FacingAngle(const FNpcifyBodyPlace& Body, const FNpcifyVec3& Point)
    {
        return std::fabs(ShortAngle(HeadingTo(Body.Position, Point) - Body.Heading) * 180.0 / FNpcifyRotationMath::Pi);
    }

    double FNpcifySceneSpace::Flat(const FNpcifyVec3& A, const FNpcifyVec3& B) { return std::hypot(A.X - B.X, A.Z - B.Z); }

    double FNpcifySceneSpace::WalkLength(const FNpcifyVec3& From, const FWalk& Walk)
    {
        double Length = 0.0;
        FNpcifyVec3 At = From;
        for (const FNpcifyVec3& Point : Walk)
        {
            Length += Flat(Point, At);
            At = Point;
        }
        return Length;
    }

    FNpcifySceneSpace::FEdgeCheck FNpcifySceneSpace::KeepsAway(FWalk Points, double Radius)
    {
        return [Points = std::move(Points), Radius](const FNpcifyVec3& A, const FNpcifyVec3& B) {
            return std::all_of(Points.begin(), Points.end(), [&](const FNpcifyVec3& P) { return SegmentDistance(A, B, P) >= Radius; });
        };
    }

    bool FNpcifySceneSpace::FindWalk(const FNpcifyVec3& From, const FNpcifyVec3& To, const FEdgeCheck& Away, FWalk& Out) const
    {
        Out.clear();
        const auto Clear = [&](const FNpcifyVec3& A, const FNpcifyVec3& B) { return Away(A, B) && Shape->WalkClear(A, B); };
        if (Clear(From, To))
        {
            Out.push_back(To);
            return true;
        }
        const std::vector<FNpcifySceneScript::FLaneNode>& Nodes = Script->Nodes;
        if (!Script->bLanes || Nodes.empty()) return false;
        const size_t Start = Nodes.size(), End = Nodes.size() + 1, Count = Nodes.size() + 2;
        std::vector<std::vector<std::pair<size_t, double>>> Links(Count);
        // The two ends join the nearest nodes that they reach in a straight line, at most 4 each.
        const auto Join = [&](const FNpcifyVec3& Point, bool bEnd) {
            std::vector<std::pair<double, size_t>> Near;
            for (size_t I = 0; I < Nodes.size(); ++I) Near.push_back({Flat(Point, Nodes[I].Floor), I});
            std::stable_sort(Near.begin(), Near.end(), [](const auto& A, const auto& B) { return A.first < B.first; });
            int Joined = 0;
            for (const auto& [Length, I] : Near)
            {
                if (!Clear(Point, Nodes[I].Floor)) continue;
                if (bEnd) Links[I].push_back({End, Length});
                else Links[Start].push_back({I, Length});
                if (++Joined == 4) break;
            }
            return Joined > 0;
        };
        for (const FNpcifySceneScript::FLaneEdge& Lane : Script->Edges)
        {
            if (!Away(Nodes[Lane.A].Floor, Nodes[Lane.B].Floor)) continue;
            Links[Lane.A].push_back({Lane.B, Lane.Length});
            Links[Lane.B].push_back({Lane.A, Lane.Length});
        }
        if (!Join(From, false) || !Join(To, true)) return false;
        std::vector<double> Cost(Count, Infinity);
        std::vector<size_t> Previous(Count, Start);
        std::vector<bool> Done(Count, false);
        Cost[Start] = 0.0;
        for (;;)
        {
            size_t Best = Count;
            for (size_t I = 0; I < Count; ++I)
            {
                if (!Done[I] && Cost[I] < Infinity && (Best == Count || Cost[I] < Cost[Best])) Best = I;
            }
            if (Best == Count) return false;
            if (Best == End) break;
            Done[Best] = true;
            for (const auto& [Next, Length] : Links[Best])
            {
                if (Cost[Best] + Length >= Cost[Next]) continue;
                Cost[Next] = Cost[Best] + Length;
                Previous[Next] = Best;
            }
        }
        Out.push_back(To);
        for (size_t At = Previous[End]; At != Start; At = Previous[At]) Out.push_back(Nodes[At].Floor);
        std::reverse(Out.begin(), Out.end());
        return true;
    }

    bool FNpcifySceneSpace::FindPlayerWalk(const FNpcifyVec3& From, const FNpcifyVec3& To, const FNpcifyVec3* Her, FWalk& Out) const
    {
        Out.clear();
        if (Flat(From, To) < 0.05) return true;
        if (Her && FindWalk(From, To, KeepsAway({*Her}, 0.5), Out)) return true;
        return FindWalk(From, To, KeepsAway({}, 0.0), Out);
    }

    bool FNpcifySceneSpace::FindSeatWalk(const FNpcifyVec3& From, const FNpcifyVec3& Seat, const FNpcifyVec3& Her, FWalk& Out) const
    {
        // First to a free point in front of the seat, then onto it: the player has no body.
        const double ToHer = HeadingTo(Seat, Her);
        for (const double Reach : {0.55, 0.75, 0.4})
        {
            const FNpcifyVec3 Before = Around(Seat, ToHer, Reach);
            if (Shape->InsideSolid({Before.X, 0.3, Before.Z}) || !FindPlayerWalk(From, Before, nullptr, Out)) continue;
            Out.push_back(Seat);
            return true;
        }
        Out.clear();
        return false;
    }

    // --- Places ---

    bool FNpcifySceneSpace::SeesBody(const FNpcifyVec3& Eye, const FNpcifyBodyPlace& Body) const
    {
        return Shape->Sees(Eye, Body.Eyes()) && Shape->Sees(Eye, Body.Chest());
    }

    bool FNpcifySceneSpace::FindSeat(const FPlayerQuery& Query, FNpcifyPlayerSpot& Out) const
    {
        std::vector<std::pair<double, const FNpcifySceneScript::FThing*>> Seats;
        for (const FNpcifySceneScript::FThing& Thing : Script->Things)
        {
            const double D = Flat(Thing.Floor, Query.Body.Position);
            if ((IsSeat(Thing.Category) || IsSeat(Thing.Id)) && D > 0.5 && D <= 2.5) Seats.push_back({D, &Thing});
        }
        std::stable_sort(Seats.begin(), Seats.end(), [](const auto& A, const auto& B) { return A.first < B.first; });
        FWalk Walk;
        for (const auto& Item : Seats)
        {
            const FNpcifySceneScript::FThing& Thing = *Item.second;
            const FNpcifyVec3 Eye(Thing.Floor.X, std::max(SeatedEye, Thing.Elevation + std::min(Thing.Size.Y, 0.5) + 0.7), Thing.Floor.Z);
            if (Shape->InsideSolid({Eye.X, Eye.Y + 0.1, Eye.Z}) || !SeesBody(Eye, Query.Body)) continue;
            if (!FindSeatWalk(Query.Current.Position, Thing.Floor, Query.Body.Position, Walk)) continue;
            Out = {Thing.Floor, Eye.Y, Thing.Id};
            return true;
        }
        return false;
    }

    FNpcifyPlayerSpot FNpcifySceneSpace::PlacePlayer(const FPlayerQuery& Query) const
    {
        const FNpcifyVec3& Her = Query.Body.Position;
        const FNpcifyPlayerSpot& Current = Query.Current;
        const double Standing = FNpcifyRoomPlaces::EyeHeight(Query.Scale);
        if (Query.Place == "stay") return Current;
        for (const FNpcifySceneScript::FAnchor& Anchor : Script->Anchors)
        {
            if (Anchor.Id != Query.Place) continue;
            // The player has no body: on a seat of the room the eyes are over it.
            const FNpcifyVec3 At = Anchor.Place(true).Position;
            if (Flat(At, Her) >= 0.7) return {At, Standing, ""};
            break;
        }
        FNpcifyPlayerSpot Spot;
        if (Query.Place == "seated" && FindSeat(Query, Spot)) return Spot;
        const bool bNear = Query.Place == "near" || Query.Place == "seated";
        const bool bFar = Query.Place == "far";
        const double Wanted = bNear ? NearDistance : bFar ? 2.6 : 1.3;
        const bool bSits = Query.Body.bSit;
        const double Reach = bSits ? 0.3 : 0.0;
        // The character does not turn to the player on a seat or in front of a thing.
        const bool bFixed = Query.bFacesThing || bSits;
        const auto Good = [&](const FNpcifyVec3& Floor) {
            const FNpcifyVec3 Eye(Floor.X, Standing, Floor.Z);
            return Shape->EyesFree(Eye) && SeesBody(Eye, Query.Body);
        };
        if (!Query.bCut && Current.Seat.empty() && std::fabs(Flat(Current.Position, Her) - Reach - Wanted) <= Wanted * KeepBand && Good(Current.Position))
        {
            return {Current.Position, Standing, ""};
        }
        FWalk Walk;
        const FNpcifySceneScript::FAnchor* Staged = Query.Anchor;
        if (!bNear && !bFar && Staged && Staged->bStaged && Flat(Staged->StagedBody, Her) < 0.15 && Good(Staged->StagedPlayer) &&
            (Query.bCut || FindPlayerWalk(Current.Position, Staged->StagedPlayer, nullptr, Walk)))
        {
            return {Staged->StagedPlayer, Standing, ""};
        }
        const double Front = (bFixed ? Query.Body.Heading : HeadingTo(Her, Current.Position)) + (Query.Side == "left" ? -0.6 : Query.Side == "right" ? 0.6 : 0.0);
        double Best = Infinity;
        for (const double Degrees : {0, 15, -15, 30, -30, 45, -45, 60, -60, 80, -80, 100, -100, 130, -130, 160, -160, 180})
        {
            for (const double Share : {1.0, 0.85, 1.2, 0.7, 1.45})
            {
                const FNpcifyVec3 At = Around(Her, Front + Degrees * FNpcifyRotationMath::Pi / 180.0, Wanted * Share + Reach);
                const double Cost = (bFixed ? std::fabs(Degrees) / 15.0 : std::fabs(Degrees) / 30.0) + std::fabs(Share - 1.0) * 4.0;
                // No walk is shorter than the straight line: a place that cannot be better needs no search.
                if (Cost + (Query.bCut ? 0.0 : Flat(At, Current.Position) * 0.15) >= Best || !Good(At)) continue;
                Walk.clear();
                if (!Query.bCut && !FindPlayerWalk(Current.Position, At, &Her, Walk)) continue;
                const double Score = Cost + WalkLength(Current.Position, Walk) * 0.15;
                if (Score >= Best) continue;
                Best = Score;
                Spot = {At, Standing, ""};
            }
        }
        if (std::isfinite(Best)) return Spot;
        Spot = Current;
        if (Current.Seat.empty()) Spot.Eye = FNpcifyRoomPlaces::EyeStanding;
        return Spot;
    }

    void FNpcifySceneSpace::FindStart(const FNpcifySceneStart& Start, double Scale, FNpcifyBodyPlace& Body, FNpcifyPlayerSpot& Player) const
    {
        using FAnchor = FNpcifySceneScript::FAnchor;
        Player = {Script->SpawnPlayer, FNpcifyRoomPlaces::EyeHeight(Scale), ""};
        FPlayerQuery Query;
        Query.Current = Player;
        Query.bCut = true;
        Query.Scale = Scale;
        const FAnchor* Named = Start.bShot && Start.Place.empty() && !Start.bPlayer ? Script->FindUsable(Start.Shot.Place) : nullptr;
        if (Named)
        {
            Body = Named->Place(Start.Shot.Action == "sit", Scale);
            if (!Body.bSit && Named->Type != "touch") Body.Heading = HeadingTo(Body.Position, Player.Position);
            FNpcifyVec3 Thing;
            const bool bThing = Start.Shot.Gaze != "camera" && Script->PointOf(Start.Shot.Gaze, Thing) && Flat(Thing, Body.Position) > 0.6;
            Query.Body = Body;
            Query.Place = Start.Shot.Player == "stay" ? "talk" : Start.Shot.Player;
            Query.Side = Start.Shot.Side;
            Query.bFacesThing = bThing;
            Query.Anchor = Named;
            Player = PlacePlayer(Query);
            if (!Body.bSit && (Named->Type != "touch" || Start.Shot.Action != "touch")) Body.Heading = HeadingTo(Body.Position, bThing ? Thing : Player.Position);
            return;
        }
        const FAnchor* First = Start.Place.empty() ? nullptr : Script->FindUsable(Start.Place);
        for (const FAnchor& Anchor : Script->Anchors)
        {
            if (First) break;
            if (Anchor.IsUsable() && Anchor.Type == "spot" && Anchor.Id != "entry") First = &Anchor;
        }
        for (const FAnchor& Anchor : Script->Anchors)
        {
            if (First) break;
            if (Anchor.IsUsable()) First = &Anchor;
        }
        if (!First) throw std::runtime_error("The scene has no place for the character.");
        Body = First->Place(Start.bSit && First->Id == Start.Place, Scale);
        if (Script->bSpawn && Start.Place.empty())
        {
            Body = {"", Script->SpawnCharacter, 0.0};
            for (const FAnchor& Anchor : Script->Anchors)
            {
                if (Anchor.Type == "sit" || Flat(Anchor.Place().Position, Script->SpawnCharacter) >= 0.5) continue;
                Body.Anchor = Anchor.Id;
                break;
            }
        }
        const auto FreeAt = [&](const FNpcifyVec3& Floor, double Eye) { return Shape->EyesFree({Floor.X, Eye, Floor.Z}); };
        if (Start.bPlayer && (!Start.Player.Seat.empty() || FreeAt(Start.Player.Position, FNpcifyRoomPlaces::EyeStanding))) Player = Start.Player;
        if (Player.Seat.empty() && (!FreeAt(Player.Position, Player.Eye) || !SeesBody(Player.EyePoint(), Body)))
        {
            Query.Body = Body;
            Query.Place = "talk";
            Query.Current = Player;
            Player = PlacePlayer(Query);
        }
        if (!Body.bSit) Body.Heading = HeadingTo(Body.Position, Player.Position);
    }
}
