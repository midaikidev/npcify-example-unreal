#pragma once

#include "Core/NpcifyCamera.h"
#include "Core/NpcifyRotationMath.h"

/**
 * The gyroscope look of a room (docs/scene-performance.md, "Gyroscope look"; device-look.ts of the web): a turn of
 * the phone turns the view, as a window into the room. An engine gives the raw sensors, not the angles of a browser.
 */
namespace Npcify
{
    /** Degrees: the yaw is positive to the left, the pitch is positive up. */
    struct FNpcifyDeviceTurn
    {
        double Yaw = 0.0;
        double Pitch = 0.0;
    };

    /** Little jitter at rest and little lag in a fast turn (the 1-euro filter, Casiez et al. 2012). */
    class FNpcifyOneEuroFilter
    {
    public:
        /** Seconds: since the last value. */
        double Filter(double Value, double Seconds);
        void Reset() { bValue = false; Rate = 0.0; }

    private:
        bool bValue = false;
        double Last = 0.0;
        double Rate = 0.0;
    };

    /**
     * The rotation of the phone from its angular velocity. The gravity holds the tilt; nothing holds the direction to
     * the side, so it can drift slowly.
     */
    class FNpcifyDeviceAttitude
    {
    public:
        /**
         * Both in the axes of the screen (X right, Y up, Z out of it): radians per second, and the direction down of
         * any length. GravityShare: how fast the gravity corrects the tilt, per second. False: no gravity came yet.
         */
        bool Move(const FNpcifyVec3& Velocity, const FNpcifyVec3& Gravity, double Delta, double GravityShare);
        void Reset() { bKnown = false; }
        /** Where the back of the phone looks. */
        FNpcifyDeviceTurn View() const;

    private:
        FNpcifyQuat Turn;
        bool bKnown = false;
    };

    /** The turn of the phone since its zero direction. */
    class FNpcifyDeviceLook
    {
    public:
        /** A larger turn than this is a view that the player can reset. */
        static constexpr double AwayDegrees = 8.0;

        /** One frame with the sensors of now. A long frame (the app was away) does not turn the view. */
        void Move(const FNpcifyVec3& Velocity, const FNpcifyVec3& Gravity, double Delta, double GravityShare = 2.0);
        /** The phone moved without a reading: the next Move() goes on from the present turn. */
        void Pause();
        /** The direction of now is the zero. */
        void Recenter();
        FNpcifyDeviceTurn Turn() const;

    private:
        /** The zero goes to where the turn is Held now. */
        void Rebase();

        FNpcifyDeviceAttitude Attitude;
        FNpcifyOneEuroFilter YawFilter;
        FNpcifyOneEuroFilter PitchFilter;
        bool bView = false;
        bool bZero = false;
        double LastYaw = 0.0;
        /** Before the filter; the yaw goes on past 180 degrees. */
        FNpcifyDeviceTurn Raw;
        FNpcifyDeviceTurn Smooth;
        FNpcifyDeviceTurn Zero;
        FNpcifyDeviceTurn Held;
    };
}
