#pragma once

#include "Core/NpcifyCamera.h"
#include "Core/NpcifyRotationMath.h"

#include <algorithm>
#include <cmath>
#include <limits>

/** The numbers and the small functions that the files of the camera share. */
namespace Npcify
{
    namespace CameraNumbers
    {
        constexpr double Infinity = std::numeric_limits<double>::infinity();
        constexpr double RadiansOfDegree = FNpcifyRotationMath::Pi / 180.0;
        constexpr double DegreesOfRadian = 180.0 / FNpcifyRotationMath::Pi;
        constexpr double FootDepth = 0.12;

        /** Longest sub-step of a slide: less than the half thickness of an arm with the camera's radius. */
        constexpr double SlideStep = 0.04;
        constexpr int PushIterations = 4;
        constexpr double PushMargin = 1e-4;

        constexpr double RecoverSeconds = 0.2;
        constexpr double PullSeconds = 0.05;
        constexpr double SolverSpeed = 3.0;
        constexpr double CutMetres = 0.75;
        constexpr double PushMetres = 0.15;
        constexpr double MinMetres = 0.1;
        constexpr double FallbackPushMetres = 1.0;
        constexpr double BodyStep = 0.01;
        constexpr double Edge = 1e-4;

        /** The part of an input that OrbitControls applies in one frame of 1/60 s. */
        constexpr double DampingShare = 0.05;
        constexpr double DampingRate = 60.0;
        constexpr double PoleMargin = 1e-6;

        constexpr double MoveSpeed = 0.8;
        constexpr double AccelerationSeconds = 0.08;
        constexpr double MaxStepSeconds = 0.1;
        constexpr double StopSpeed = 0.001;
        constexpr double ReturnSeconds = 0.45;
        constexpr double AwayMetres = 0.02;

        inline double Clamp(double Value, double Low, double High)
        {
            return std::min(std::max(Value, Low), High);
        }

        inline double Finite(double Value, double Fallback)
        {
            return std::isfinite(Value) ? Value : Fallback;
        }

        inline double Distance(const FNpcifyVec3& A, const FNpcifyVec3& B)
        {
            return (A - B).Length();
        }

        /** Pushes P out of the obstacles of a distance field. True when it moved. */
        template <typename TField>
        bool PushOut(const TField& Field, FNpcifyVec3& P, FNpcifyVec3& Normal)
        {
            bool bMoved = false;
            for (int I = 0; I < PushIterations; ++I)
            {
                const double Value = Field.FreeDistance(P, Normal);
                if (Value >= 0.0) break;
                P = P + Normal * (-Value + PushMargin);
                bMoved = true;
            }
            return bMoved;
        }

        /** Moves From to To in the free space of a distance field: at a surface the motion goes along it. */
        template <typename TField>
        FNpcifyVec3 SlideIn(const TField& Field, const FNpcifyVec3& From, const FNpcifyVec3& To)
        {
            FNpcifyVec3 P = From;
            FNpcifyVec3 Normal;
            PushOut(Field, P, Normal);
            FNpcifyVec3 Rest = To - P;
            FNpcifyVec3 Free = P;
            const int Limit = static_cast<int>(std::min(std::ceil(Rest.Length() / SlideStep), 1.0e6)) + 8;
            for (int I = 0; I < Limit; ++I)
            {
                const double Left = Rest.Length();
                if (!(Left >= 1e-9)) break;
                const double K = std::min(1.0, SlideStep / Left);
                P = P + Rest * K;
                Rest = Rest - Rest * K;
                if (Field.FreeDistance(P, Normal) < 0.0)
                {
                    // The surface takes the part of the motion that goes into it.
                    for (int J = 0; J < PushIterations; ++J)
                    {
                        const double Value = Field.FreeDistance(P, Normal);
                        if (Value >= 0.0) break;
                        P = P + Normal * (-Value + PushMargin);
                        const double Into = FNpcifyVec3::Dot(Rest, Normal);
                        if (Into < 0.0) Rest = Rest - Normal * Into;
                    }
                    // Held between obstacles: stay at the last free place of the path.
                    if (Field.FreeDistance(P, Normal) < 0.0) break;
                }
                Free = P;
            }
            return Free;
        }

        inline FNpcifyVec3 Lerp(const FNpcifyVec3& A, const FNpcifyVec3& B, double T)
        {
            return A + (B - A) * T;
        }

        inline double HalfTangent()
        {
            return std::tan(FNpcifyCameraViews::FovDegrees * FNpcifyRotationMath::Pi / 360.0);
        }

        inline FNpcifyCameraView PresetNumbers(ENpcifyCameraMode Mode)
        {
            switch (Mode)
            {
            case ENpcifyCameraMode::Face:
                return {{0.0, 1.65, 0.7}, {0.0, 1.55, 0.0}};
            case ENpcifyCameraMode::Galgame:
                return {{0.0, 1.65, 1.0}, {0.0, 1.4, 0.0}};
            default:
                return {{0.0, 1.6, 2.5}, {0.0, 0.9, 0.0}};
            }
        }

        inline double Azimuth(const FNpcifyVec3& Way)
        {
            return std::atan2(Way.X, Way.Z);
        }

        inline double Elevation(const FNpcifyVec3& Way)
        {
            return std::asin(Clamp(Way.Y, -1.0, 1.0));
        }

        inline FNpcifyVec3 WayOf(double InAzimuth, double InElevation)
        {
            return {
                std::sin(InAzimuth) * std::cos(InElevation),
                std::sin(InElevation),
                std::cos(InAzimuth) * std::cos(InElevation)};
        }

        /** The axes of a camera that looks along -Back with the world's up. */
        inline void Axes(const FNpcifyVec3& Way, const FNpcifyVec3& FallbackRight, FNpcifyCameraFrame& Out)
        {
            Out.Back = Way;
            const double Flat = std::hypot(Way.X, Way.Z);
            Out.Right = Flat > 1e-9 ? FNpcifyVec3(Way.Z / Flat, 0.0, -Way.X / Flat) : FallbackRight;
            Out.Up = FNpcifyVec3::Cross(Out.Back, Out.Right);
        }
    }
}
