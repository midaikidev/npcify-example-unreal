#include "Core/NpcifyRoom.h"

#include "NpcifyCameraMath.h"

#include "Core/NpcifyApiClient.h"
#include "Core/NpcifyGlb.h"
#include "Core/NpcifyJson.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace Npcify
{
    using namespace CameraNumbers;

    namespace
    {
        using FValue = FNpcifyMsgPackValue;

        constexpr double WallClearance = 0.25;
        constexpr double EyeClearance = 0.3;
        constexpr double BoxMargin = 0.05;
        constexpr double SeeTolerance = 0.15;
        constexpr double TalkDistance = 1.3;

        [[noreturn]] void Refuse(const std::string& What)
        {
            throw std::runtime_error("The scene file cannot be used: " + What + ".");
        }

        const FValue& Need(const FValue& From, const char* Key)
        {
            const FValue* Found = From.IsMap() ? From.FindField(Key) : nullptr;
            if (!Found) Refuse(std::string("no ") + Key);
            return *Found;
        }

        const FValue* Find(const FValue& From, const char* Key)
        {
            const FValue* Found = From.IsMap() ? From.FindField(Key) : nullptr;
            return Found && !Found->IsNull() ? Found : nullptr;
        }

        std::string Text(const FValue& From, const char* Key)
        {
            const FValue* Found = Find(From, Key);
            return Found ? Found->AsString() : std::string();
        }

        double Number(const FValue& Value)
        {
            const double Out = Value.AsDouble(std::numeric_limits<double>::quiet_NaN());
            // A room is some metres large. A number out of this range is a damaged file.
            if (!std::isfinite(Out) || std::fabs(Out) > 1.0e5) Refuse("a number is out of its range");
            return Out;
        }

        double Number(const FValue& From, const char* Key, double Default)
        {
            const FValue* Found = Find(From, Key);
            return Found && Found->IsNumber() ? Number(*Found) : Default;
        }

        FNpcifyVec3 Point(const FValue& Value)
        {
            if (!Value.IsArray() || Value.ArrayValue.size() < 3) Refuse("a point has fewer than 3 numbers");
            return {Number(Value.ArrayValue[0]), Number(Value.ArrayValue[1]), Number(Value.ArrayValue[2])};
        }

        /** A point on the floor: [x, z] or [x, y, z]. */
        FNpcifyVec3 FloorPoint(const FValue& Value)
        {
            if (!Value.IsArray() || Value.ArrayValue.size() < 2) Refuse("a floor point has fewer than 2 numbers");
            return {Number(Value.ArrayValue[0]), 0.0, Number(Value.ArrayValue[Value.ArrayValue.size() > 2 ? 2 : 1])};
        }

        FNpcifyRoomBox Box(const FValue& Value)
        {
            const FNpcifyVec3 Center = Point(Need(Value, "center"));
            const FNpcifyVec3 Half = Point(Need(Value, "size")) * 0.5;
            return {Center - Half, Center + Half};
        }

        const std::vector<FValue>& List(const FValue& From, const char* Key)
        {
            static const std::vector<FValue> None;
            const FValue* Found = Find(From, Key);
            return Found && Found->IsArray() ? Found->ArrayValue : None;
        }

        std::string FileOf(const FValue& Entry)
        {
            const std::string Name = Text(Entry, "file");
            if (!FNpcifyRoomManifest::IsFileName(Name)) Refuse("a file name is not a name in the folder of the scene");
            return Name;
        }

        /** The seat check of the asset (seatApproved of scene-manifest.ts). */
        bool SeatApproved(const FValue& Anchor)
        {
            const FValue* Contact = Find(Anchor, "contact");
            return Text(Anchor, "type") == "sit" && Contact && Contact->IsNumber() && Contact->AsDouble() <= 0.0 && !List(Anchor, "entries").empty();
        }

        /** The free space in a box, as a distance field. */
        double InBox(const FNpcifyRoomBox& B, const FNpcifyVec3& P, FNpcifyVec3& Normal)
        {
            const FNpcifyVec3 C = (B.Min + B.Max) * 0.5;
            const FNpcifyVec3 Half = (B.Max - B.Min) * 0.5;
            const FNpcifyVec3 D = P - C;
            const double Q[3] = {std::fabs(D.X) - Half.X, std::fabs(D.Y) - Half.Y, std::fabs(D.Z) - Half.Z};
            const double Way[3] = {D.X > 0.0 ? -1.0 : 1.0, D.Y > 0.0 ? -1.0 : 1.0, D.Z > 0.0 ? -1.0 : 1.0};
            const FNpcifyVec3 Out(std::max(Q[0], 0.0), std::max(Q[1], 0.0), std::max(Q[2], 0.0));
            const double Outside = Out.Length();
            if (Outside > 0.0)
            {
                Normal = {Way[0] * Out.X / Outside, Way[1] * Out.Y / Outside, Way[2] * Out.Z / Outside};
                return -Outside;
            }
            const int Axis = Q[0] >= Q[1] && Q[0] >= Q[2] ? 0 : Q[1] >= Q[2] ? 1 : 2;
            Normal = {Axis == 0 ? Way[0] : 0.0, Axis == 1 ? Way[1] : 0.0, Axis == 2 ? Way[2] : 0.0};
            return -Q[Axis];
        }

        FNpcifyRoomBox Grown(const FNpcifyRoomBox& B, double By)
        {
            const FNpcifyVec3 Margin(By, By, By);
            return {B.Min - Margin, B.Max + Margin};
        }

        /** Ericson, Real-Time Collision Detection 5.1.5. */
        FNpcifyVec3 ClosestOnTriangle(const FNpcifyVec3& P, const std::array<FNpcifyVec3, 3>& T)
        {
            const auto Dot = FNpcifyVec3::Dot;
            const FNpcifyVec3 &A = T[0], &B = T[1], &C = T[2];
            const FNpcifyVec3 Ab = B - A, Ac = C - A, Ap = P - A, Bp = P - B, Cp = P - C;
            const double D1 = Dot(Ab, Ap), D2 = Dot(Ac, Ap);
            if (D1 <= 0.0 && D2 <= 0.0) return A;
            const double D3 = Dot(Ab, Bp), D4 = Dot(Ac, Bp);
            if (D3 >= 0.0 && D4 <= D3) return B;
            const double Vc = D1 * D4 - D3 * D2;
            if (Vc <= 0.0 && D1 >= 0.0 && D3 <= 0.0) return A + Ab * (D1 / (D1 - D3));
            const double D5 = Dot(Ab, Cp), D6 = Dot(Ac, Cp);
            if (D6 >= 0.0 && D5 <= D6) return C;
            const double Vb = D5 * D2 - D1 * D6;
            if (Vb <= 0.0 && D2 >= 0.0 && D6 <= 0.0) return A + Ac * (D2 / (D2 - D6));
            const double Va = D3 * D6 - D5 * D4;
            if (Va <= 0.0 && D4 - D3 >= 0.0 && D5 - D6 >= 0.0) return B + (C - B) * ((D4 - D3) / (D4 - D3 + D5 - D6));
            const double Share = 1.0 / (Va + Vb + Vc);
            return A + Ab * (Vb * Share) + Ac * (Vc * Share);
        }

        /** Moeller-Trumbore: the share of the segment at a hit in (0, 1), or -1. */
        double SegmentHit(const FNpcifyVec3& O, const FNpcifyVec3& Way, const std::array<FNpcifyVec3, 3>& T)
        {
            const FNpcifyVec3 E1 = T[1] - T[0], E2 = T[2] - T[0];
            const FNpcifyVec3 H = FNpcifyVec3::Cross(Way, E2);
            const double Det = FNpcifyVec3::Dot(E1, H);
            if (std::fabs(Det) < 1e-12) return -1.0;
            const FNpcifyVec3 S = O - T[0];
            const double U = FNpcifyVec3::Dot(S, H) / Det;
            if (U < 0.0 || U > 1.0) return -1.0;
            const FNpcifyVec3 Q = FNpcifyVec3::Cross(S, E1);
            const double V = FNpcifyVec3::Dot(Way, Q) / Det;
            if (V < 0.0 || U + V > 1.0) return -1.0;
            const double K = FNpcifyVec3::Dot(E2, Q) / Det;
            return K > 0.0 && K < 1.0 ? K : -1.0;
        }

        double FlatDistance(const FNpcifyVec3& A, const FNpcifyVec3& B) { return std::hypot(A.X - B.X, A.Z - B.Z); }
    }

    // --- Addresses ---

    std::string FNpcifyRoomUrls::Endpoint(const std::string& BaseUrl, const std::string& SceneId, const std::string& CharacterId)
    {
        if (SceneId.empty()) throw std::invalid_argument("SceneId must not be empty.");
        const std::string Url = FNpcifyApiClient::NormalizeBaseUrl(BaseUrl) + "/scenes/" + FNpcifyProtocol::UrlEncode(SceneId) + "/files";
        return CharacterId.empty() ? Url : Url + "?avatarId=" + FNpcifyProtocol::UrlEncode(CharacterId);
    }

    FNpcifyRoomUrls FNpcifyRoomUrls::Parse(const std::string& Json)
    {
        const FValue Root = FNpcifyJson::Parse(Json);
        FNpcifyRoomUrls Out;
        Out.Manifest = Text(Root, "manifest");
        Out.Splat = Text(Root, "splatDraft");
        Out.Collider = Text(Root, "collider");
        if (const FValue* Pictures = Find(Root, "backdrops"); Pictures && Pictures->IsMap())
        {
            for (const auto& [Name, Url] : Pictures->MapValue) Out.Pictures[Name] = Url.AsString();
        }
        if (Out.Manifest.empty() || Out.Splat.empty() || Out.Collider.empty()) Refuse("a file of the scene is missing");
        return Out;
    }

    // --- Manifest ---

    bool FNpcifyRoomManifest::IsFileName(const std::string& Name)
    {
        return !Name.empty() && Name.size() <= 200 && Name[0] != '.' &&
            std::all_of(Name.begin(), Name.end(), [](unsigned char C) { return std::isalnum(C) != 0 || C == '.' || C == '-' || C == '_'; });
    }

    FNpcifyRoomManifest FNpcifyRoomManifest::Parse(const std::string& Json)
    {
        if (Json.size() > MaxBytes) Refuse("it is too large");
        const FValue Root = FNpcifyJson::Parse(Json);
        if (Text(Root, "format") != "npcify-scene-asset" || Need(Root, "version").AsInt64() != 1) Refuse("it is not a npcify-scene-asset version 1");
        FNpcifyRoomManifest Out;
        Out.Name = Text(Root, "name");
        Out.Title = Text(Root, "title");
        Out.Revision = static_cast<int>(Number(Root, "revision", 0.0));
        if (const FValue* Generator = Find(Root, "generator")) Out.Provenance = Text(*Generator, "provenance");
        const FValue& Bounds = Need(Root, "bounds");
        Out.Bounds = {FloorPoint(Need(Bounds, "min")), FloorPoint(Need(Bounds, "max"))};
        Out.Bounds.Max.Y = Number(Need(Bounds, "height"));
        Out.CameraBox = Box(Need(Need(Root, "camera"), "box"));
        const FValue& Files = Need(Root, "files");
        Out.SplatFile = FileOf(Need(Files, "splatDraft"));
        Out.ColliderFile = FileOf(Need(Files, "collider"));
        for (const FValue& Item : List(Root, "anchors"))
        {
            FAnchor Anchor;
            Anchor.Id = Text(Item, "id");
            Anchor.Type = Text(Item, "type");
            Anchor.Floor = FloorPoint(Need(Item, "position"));
            if (const FValue* Stand = Find(Item, "stand"))
            {
                Anchor.bStand = true;
                Anchor.Stand = FloorPoint(*Stand);
            }
            Anchor.bSeatApproved = SeatApproved(Item);
            Out.Anchors.push_back(std::move(Anchor));
        }
        const FValue* Spawn = Find(Root, "spawn");
        const FValue* Spawns = Find(Root, "spawns");
        // Only revision 2 has checked pairs of places. An older file gives the place of the player only.
        Out.bSpawn = Spawn != nullptr && Out.Revision >= 2;
        if (!Spawn && Spawns && Spawns->IsMap() && !Spawns->MapValue.empty()) Spawn = &Spawns->MapValue.begin()->second;
        if (Spawn)
        {
            Out.SpawnPlayer = FloorPoint(Need(*Spawn, "player"));
            Out.SpawnCharacter = FloorPoint(Need(*Spawn, "character"));
        }
        else
        {
            const auto Entry = std::find_if(Out.Anchors.begin(), Out.Anchors.end(), [](const FAnchor& Item) { return Item.Id == "entry"; });
            Out.SpawnPlayer = Entry != Out.Anchors.end() ? Entry->Floor : (Out.CameraBox.Min + Out.CameraBox.Max) * 0.5;
            Out.SpawnPlayer.Y = 0.0;
        }
        for (const FValue& Item : List(Root, "backdrops"))
        {
            const FValue* Right = Find(Item, "right");
            const std::vector<FValue>& Size = List(Item, "size");
            // The web draws only the planes, and it cuts the glass only for a plane that it draws.
            if (Text(Item, "kind") != "plane" || !Right || Size.size() < 2) continue;
            if (Out.Pictures.size() >= MaxPictures) Refuse("it has too many window pictures");
            FNpcifyRoomPicture Picture;
            Picture.File = FileOf(Need(Item, "image"));
            Picture.Center = Point(Need(Item, "center"));
            Picture.Right = Point(*Right).Normalized();
            Picture.Width = Number(Size[0]);
            Picture.Height = Number(Size[1]);
            Out.Pictures.push_back(std::move(Picture));
            for (const FValue& Cut : List(Item, "cuts"))
            {
                if (Out.Cuts.size() >= MaxPictures * 8) Refuse("it has too many cuts");
                Out.Cuts.push_back(Box(Cut));
            }
        }
        if (const FValue* Limit = Find(Root, "characterLight"))
        {
            Out.MaxTint = std::max(1.0, Number(*Limit, "maxTint", Out.MaxTint));
            const std::vector<FValue>& Gain = List(*Limit, "gain");
            if (Gain.size() >= 2)
            {
                Out.GainLow = Number(Gain[0]);
                Out.GainHigh = Number(Gain[1]);
            }
        }
        if (const FValue* Light = Find(Root, "light"))
        {
            const FValue& Key = Need(*Light, "key");
            const FValue& Sky = Need(*Light, "hemi");
            Out.Light.KeyColor = Point(Need(Key, "color"));
            Out.Light.KeyIntensity = Number(Need(Key, "intensity"));
            const FNpcifyVec3 Way = Point(Need(Key, "direction"));
            if (Way.Length() > 1e-6) Out.Light.KeyDirection = Way.Normalized();
            Out.Light.Sky = Point(Need(Sky, "sky"));
            Out.Light.Ground = Point(Need(Sky, "ground"));
            Out.Light.HemisphereIntensity = Number(Need(Sky, "intensity"));
        }
        return Out;
    }

    FNpcifyVec3 FNpcifyRoomManifest::PlayerStart() const { return SpawnPlayer; }

    // --- Shape ---

    std::shared_ptr<const FNpcifyRoomShape> FNpcifyRoomShape::Read(const uint8_t* Data, size_t Size, const FNpcifyRoomManifest& Manifest)
    {
        FNpcifyGlb Glb;
        if (!Glb.Open(Data, Size) || !Glb.IsTree() || Glb.CountTriangles() > static_cast<int64_t>(MaxTriangles)) Refuse("the collider cannot be read");
        auto Out = std::make_shared<FNpcifyRoomShape>();
        Out->Bounds = Manifest.Bounds;
        Out->CameraBox = Grown(Manifest.CameraBox, BoxMargin);
        const auto NameOf = [&Glb](int Node) {
            for (int At = Node; At >= 0; At = Glb.Parents()[static_cast<size_t>(At)])
            {
                const FValue* Item = Glb.Item("nodes", At);
                const std::string Name = Item ? Text(*Item, "name") : std::string();
                if (!Name.empty()) return Name;
            }
            return std::string();
        };
        for (const int Node : Glb.SceneOrder())
        {
            const FValue* Item = Glb.Item("nodes", Node);
            const FValue* Mesh = Item ? Glb.Item("meshes", FNpcifyGlb::Integer(*Item, "mesh")) : nullptr;
            if (!Mesh) continue;
            const FNpcifyTransform& ToRoom = Glb.Worlds()[static_cast<size_t>(Node)];
            for (const FValue& Primitive : FNpcifyGlb::Array(*Mesh, "primitives"))
            {
                const FValue* Attributes = Primitive.FindField("attributes");
                std::vector<float> Places, Index;
                int Components = 0;
                if (!Attributes || !Glb.ReadAccessor(FNpcifyGlb::Integer(*Attributes, "POSITION"), Places, Components) || Components != 3) Refuse("the collider has no places");
                const int64_t Indices = FNpcifyGlb::Integer(Primitive, "indices");
                if (Indices >= 0 && (!Glb.ReadAccessor(Indices, Index, Components) || Components != 1)) Refuse("the collider has no indices");
                const size_t Points = Places.size() / 3;
                const size_t Corners = Indices >= 0 ? Index.size() : Points;
                std::vector<std::array<FNpcifyVec3, 3>> Triangles(Corners / 3);
                for (size_t I = 0; I < Triangles.size() * 3; ++I)
                {
                    const size_t P = Indices >= 0 ? static_cast<size_t>(std::max(Index[I], 0.0f)) : I;
                    if (P >= Points) Refuse("the collider has an index out of its range");
                    const FNpcifyVec3 At = ToRoom.Point({Places[P * 3], Places[P * 3 + 1], Places[P * 3 + 2]});
                    if (!std::isfinite(At.X + At.Y + At.Z)) Refuse("the collider has a place that is not a number");
                    Triangles[I / 3][I % 3] = At;
                }
                if (!Triangles.empty()) Out->AddPart(NameOf(Node), std::move(Triangles));
                if (Out->GetTriangleCount() > MaxTriangles) Refuse("the collider has too many triangles");
            }
        }
        if (Out->Parts.empty()) Refuse("the collider is empty");
        return Out;
    }

    size_t FNpcifyRoomShape::GetTriangleCount() const
    {
        size_t Sum = 0;
        for (const FPart& Part : Parts) Sum += Part.Triangles.size();
        return Sum;
    }

    void FNpcifyRoomShape::AddPart(const std::string& Name, std::vector<std::array<FNpcifyVec3, 3>> Triangles)
    {
        FPart Part;
        Part.bFloor = Name == "floor";
        Part.bCeiling = Name == "ceiling";
        Part.Box = {Triangles[0][0], Triangles[0][0]};
        for (const auto& Triangle : Triangles)
        {
            for (const FNpcifyVec3& P : Triangle)
            {
                Part.Box.Min = {std::min(Part.Box.Min.X, P.X), std::min(Part.Box.Min.Y, P.Y), std::min(Part.Box.Min.Z, P.Z)};
                Part.Box.Max = {std::max(Part.Box.Max.X, P.X), std::max(Part.Box.Max.Y, P.Y), std::max(Part.Box.Max.Z, P.Z)};
            }
        }
        if (!Part.bFloor && !Part.bCeiling && Name.rfind("wall", 0) != 0)
        {
            // The generator writes each fitted box as 12 triangles in a row.
            const size_t Piece = Triangles.size() % 12 == 0 ? 12 : Triangles.size();
            for (size_t Start = 0; Start < Triangles.size(); Start += Piece)
            {
                FNpcifyVec3 Middle;
                for (size_t I = Start; I < Start + Piece; ++I)
                {
                    for (const FNpcifyVec3& P : Triangles[I]) Middle = Middle + P * (1.0 / static_cast<double>(Piece * 3));
                }
                std::vector<FPlane> Planes;
                for (size_t I = Start; I < Start + Piece; ++I)
                {
                    const auto& T = Triangles[I];
                    FNpcifyVec3 N = FNpcifyVec3::Cross(T[1] - T[0], T[2] - T[0]);
                    const double Length = N.Length();
                    if (Length < 1e-9) continue;
                    N = N * (1.0 / Length);
                    double D = FNpcifyVec3::Dot(N, T[0]);
                    if (FNpcifyVec3::Dot(N, Middle) - D > 0.0)
                    {
                        N = N * -1.0;
                        D = -D;
                    }
                    Planes.push_back({N, D});
                }
                Part.Solids.push_back(std::move(Planes));
            }
        }
        Part.Triangles = std::move(Triangles);
        Parts.push_back(std::move(Part));
    }

    const FNpcifyRoomShape::FPart* FNpcifyRoomShape::SolidAt(const FNpcifyVec3& P) const
    {
        for (const FPart& Part : Parts)
        {
            const FNpcifyRoomBox& B = Part.Box;
            if (Part.Solids.empty() || P.X < B.Min.X || P.X > B.Max.X || P.Y < B.Min.Y || P.Y > B.Max.Y || P.Z < B.Min.Z || P.Z > B.Max.Z) continue;
            for (const std::vector<FPlane>& Planes : Part.Solids)
            {
                if (std::all_of(Planes.begin(), Planes.end(), [&P](const FPlane& Plane) { return FNpcifyVec3::Dot(Plane.N, P) - Plane.D <= 0.0; })) return &Part;
            }
        }
        return nullptr;
    }

    bool FNpcifyRoomShape::InsideSolid(const FNpcifyVec3& P) const
    {
        return P.X < Bounds.Min.X || P.X > Bounds.Max.X || P.Z < Bounds.Min.Z || P.Z > Bounds.Max.Z || P.Y < 0.0 || P.Y > Bounds.Max.Y || SolidAt(P) != nullptr;
    }

    double FNpcifyRoomShape::Nearest(const FNpcifyVec3& P, const FPart* Only, FNpcifyVec3& Out) const
    {
        double Best = Infinity;
        for (const FPart& Part : Parts)
        {
            if (Only ? &Part != Only : Part.bFloor) continue;
            const FNpcifyVec3 Away(
                std::max({Part.Box.Min.X - P.X, 0.0, P.X - Part.Box.Max.X}),
                std::max({Part.Box.Min.Y - P.Y, 0.0, P.Y - Part.Box.Max.Y}),
                std::max({Part.Box.Min.Z - P.Z, 0.0, P.Z - Part.Box.Max.Z}));
            if (Away.Length() >= Best) continue;
            for (const auto& Triangle : Part.Triangles)
            {
                const FNpcifyVec3 At = ClosestOnTriangle(P, Triangle);
                const double D = Distance(P, At);
                if (D < Best)
                {
                    Best = D;
                    Out = At;
                }
            }
        }
        return Best;
    }

    double FNpcifyRoomShape::Clearance(const FNpcifyVec3& P) const
    {
        FNpcifyVec3 At;
        return Nearest(P, nullptr, At);
    }

    bool FNpcifyRoomShape::Sees(const FNpcifyVec3& From, const FNpcifyVec3& To) const
    {
        const FNpcifyVec3 Way = To - From;
        const double Length = Way.Length();
        double First = Infinity;
        for (const FPart& Part : Parts)
        {
            if (Part.bFloor) continue;
            for (const auto& Triangle : Part.Triangles)
            {
                const double Hit = SegmentHit(From, Way, Triangle);
                if (Hit >= 0.0) First = std::min(First, Hit * Length);
            }
        }
        return First > Length - SeeTolerance;
    }

    bool FNpcifyRoomShape::WalkClear(const FNpcifyVec3& From, const FNpcifyVec3& To) const
    {
        const double Length = FlatDistance(From, To);
        if (Length < 0.05) return true;
        const FNpcifyVec3 Way((To.X - From.X) / Length, 0.0, (To.Z - From.Z) / Length);
        const FNpcifyVec3 Rest = Way * std::max(Length - 0.25, 0.0);
        for (const double Side : {-0.2, 0.0, 0.2})
        {
            for (const double Height : {0.3, 0.9})
            {
                const FNpcifyVec3 Start(From.X - Way.Z * Side, Height, From.Z + Way.X * Side);
                for (const FPart& Part : Parts)
                {
                    if (Part.bFloor || Part.bCeiling) continue;
                    for (const auto& Triangle : Part.Triangles)
                    {
                        if (SegmentHit(Start, Rest, Triangle) >= 0.0) return false;
                    }
                }
            }
        }
        return true;
    }

    double FNpcifyRoomShape::FreeDistance(const FNpcifyVec3& P, FNpcifyVec3& Normal) const
    {
        FNpcifyVec3 Inward, Way, At;
        const double Inside = InBox(Bounds, P, Inward);
        double Value = Inside - WallClearance;
        Way = Inward;
        if (Inside >= 0.0)
        {
            const FPart* Solid = SolidAt(P);
            const double D = Nearest(P, Solid, At);
            const double Sign = Solid ? -1.0 : 1.0;
            Value = Sign * D - WallClearance;
            if (D > 1e-9 && std::isfinite(D)) Way = (P - At) * (Sign / D);
            // The floor has no clearance: the bounds only keep the camera above it.
            if (Inside < Value)
            {
                Value = Inside;
                Way = Inward;
            }
        }
        const double Box = InBox(CameraBox, P, Inward);
        Normal = Box < Value ? Inward : Way;
        return std::min(Box, Value);
    }

    bool FNpcifyRoomShape::EyesFree(const FNpcifyVec3& P) const
    {
        return P.X >= CameraBox.Min.X && P.X <= CameraBox.Max.X && P.Z >= CameraBox.Min.Z && P.Z <= CameraBox.Max.Z &&
            !InsideSolid(P) && !InsideSolid({P.X, 0.3, P.Z}) && Clearance(P) >= EyeClearance;
    }

    // --- Places ---

    double FNpcifyRoomPlaces::EyeHeight(double BodyScale)
    {
        return std::min(std::max(1.64 * Finite(BodyScale, 1.0) - 0.06, 1.25), EyeStanding);
    }

    std::array<FNpcifyVec3, 7> FNpcifyRoomPlaces::BodyPoints() const
    {
        std::array<FNpcifyVec3, 7> Out;
        const double Heights[7] = {1.78, 1.64, 1.52, 1.3, 0.95, 0.5, 0.06};
        for (size_t I = 0; I < 7; ++I) Out[I] = {Character.X, Heights[I], Character.Z};
        return Out;
    }

    FNpcifyVec3 FNpcifyRoomPlaces::LookPoint(const FNpcifyVec3& From) const
    {
        // Nearer than 1.4 m the look goes up to the eyes of the character.
        const double Near = Clamp((1.4 - FlatDistance(Character, From)) / 0.8, 0.0, 1.0);
        const double Share = 0.6 + 0.4 * Near;
        return {Character.X, 1.64 * Share + 1.3 * (1.0 - Share), Character.Z};
    }

    FNpcifyRoomPlaces FNpcifyRoomPlaces::Find(const FNpcifyRoomManifest& Manifest, const FNpcifyRoomShape& Shape, double BodyScale)
    {
        using FAnchor = FNpcifyRoomManifest::FAnchor;
        const auto Usable = [](const FAnchor& A) { return A.Type != "sit" || A.bSeatApproved || A.bStand; };
        const FAnchor* First = nullptr;
        for (const FAnchor& Anchor : Manifest.Anchors)
        {
            if (!Usable(Anchor)) continue;
            if (!First) First = &Anchor;
            if (Anchor.Type == "spot" && Anchor.Id != "entry")
            {
                First = &Anchor;
                break;
            }
        }
        if (!First) Refuse("it has no place for the character");
        FNpcifyRoomPlaces Out;
        Out.Character = Manifest.bSpawn ? Manifest.SpawnCharacter : First->StandPoint();
        const double Height = EyeHeight(BodyScale);
        const auto EyesAt = [Height](const FNpcifyVec3& Floor) { return FNpcifyVec3(Floor.X, Height, Floor.Z); };
        const auto Good = [&](const FNpcifyVec3& Eyes) {
            const auto Body = Out.BodyPoints();
            return Shape.EyesFree(Eyes) && Shape.Sees(Eyes, Body[1]) && Shape.Sees(Eyes, Body[3]);
        };
        Out.Eyes = EyesAt(Manifest.PlayerStart());
        if (!Good(Out.Eyes))
        {
            // A place to talk near the character, first in the direction that the player comes from.
            const double Front = std::atan2(Out.Eyes.X - Out.Character.X, Out.Eyes.Z - Out.Character.Z);
            FNpcifyVec3 Best = Out.Eyes;
            double Score = Infinity;
            for (const double Degrees : {0, 15, -15, 30, -30, 45, -45, 60, -60, 80, -80, 100, -100, 130, -130, 160, -160, 180})
            {
                for (const double Scale : {1.0, 0.85, 1.2, 0.7, 1.45})
                {
                    const double Angle = Front + Degrees * FNpcifyRotationMath::Pi / 180.0;
                    const FNpcifyVec3 Eyes = EyesAt(Out.Character + FNpcifyVec3(std::sin(Angle), 0.0, std::cos(Angle)) * (TalkDistance * Scale));
                    const double Cost = std::fabs(Degrees) / 30.0 + std::fabs(Scale - 1.0) * 4.0;
                    if (Cost < Score && Good(Eyes))
                    {
                        Score = Cost;
                        Best = Eyes;
                    }
                }
            }
            Out.Eyes = Best;
            if (!std::isfinite(Score)) Out.Eyes.Y = EyeStanding;
        }
        Out.Heading = std::atan2(Out.Eyes.X - Out.Character.X, Out.Eyes.Z - Out.Character.Z);
        return Out;
    }
}
