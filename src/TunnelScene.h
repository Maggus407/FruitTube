#pragma once

#include "SliceAnalyzer.h"

#include <cstdint>
#include <vector>

namespace capsule
{

/** One vertex of the triangle mesh handed to the GPU.
    Positions are in normalised device coordinates (-1..1 on both axes). */
struct Vertex
{
    float x, y;
    float r, g, b, a;
    float edge;  // -1 / +1 across the width of a line, used for soft edges
    float cover; // 0 = glows: adds its light to what is behind it; 1 = solid: hides what is behind it
};

/** Where the viewer stands: orbiting the middle of the capsule, always looking at it. */
struct Camera
{
    static constexpr float minDistance = 3.6f; // stays outside the capsule, so nothing gets behind the viewer
    static constexpr float maxDistance = 14.0f;
    static constexpr float maxPitch = 1.45f;

    float yaw = 0.6f;      // radians; positive turns the front end of the capsule to the right
    float pitch = 0.28f;   // radians; positive looks down onto the capsule
    float distance = 5.0f; // capsule radius = 1
};

/** A point of the 3D scene as it lands on screen. */
struct ScreenPoint
{
    float x, y;  // view units: half the view height = 1, y up, not yet divided by the aspect ratio
    float scale; // on-screen size of one world unit at that point; larger = nearer
};

/** Holds the shape of the sound right now plus its recent history and turns them,
    together with the capsule around them, into a triangle mesh.

    The capsule is a tube of radius 1 along the z axis. The newest shape sits at the
    front end and follows the sound live; copies of it drift toward the back end as
    history. Filled shapes are solid, so the nearer ones hide those behind them.
    Pure geometry, no GPU code. */
class TunnelScene
{
public:
    static constexpr int maxSlices = 48;         // history shapes along the capsule
    static constexpr float travelSeconds = 1.6f; // front end to back end at speed 1

    TunnelScene();

    /** Moves the history toward the back. Returns true when a copy of the live slice
        was added to the history. */
    bool advance (double seconds, float speed);

    /** The shape at the front end. Refill it every frame. */
    Slice& liveSlice (Mode mode);

    /** What the live shape leaves behind as history. Fill it in to give the history a calmer
        shape than the live one; while it is empty, the live shape itself is copied. */
    Slice& historySlice() { return history; }

    /** A thin second outline at the front end, for the peak hold. Empty = not drawn. */
    Slice& peakSlice() { return peak; }

    /** Faint helper lines at the front end: scales and markers. A point's intensity is
        its opacity. Lines with fewer than two points are skipped. */
    std::vector<Slice>& guides() { return guideLines; }

    void clear();
    int getNumSlices() const { return count; } // history only, without the live slice

    /** Builds the mesh. aspect = width / height, viewHeightPixels is used to keep
        every line fine: about two to three pixels wide at any zoom. */
    void build (const Camera& camera, float aspect, float viewHeightPixels,
                std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const;

    /** z position of a shape of the given age: 0 = live (front end) .. 1 = oldest (back end). */
    static float zAtAge (float age);

    static ScreenPoint project (float x, float y, float z, const Camera& camera);

    /** The reverse of project() for a point known to lie at depth z: finds the x and y
        that land on the given screen position. Returns false when there is no such point
        in front of the viewer. */
    static bool unproject (float screenX, float screenY, float z, const Camera& camera, float& x, float& y);

private:
    struct FlyingSlice
    {
        Slice slice;
        Mode mode = Mode::frequency;
        float age = 0.0f;
    };

    const FlyingSlice& sliceAt (int index) const; // 0 = oldest

    std::vector<FlyingSlice> ring;
    int head = 0; // index of the oldest slice
    int count = 0;

    FlyingSlice live;
    Slice history;
    Slice peak;
    std::vector<Slice> guideLines;

    float sinceLastSlice = 1.0f; // distance (in ages) travelled since the last history copy
    float ringPhase = 0.0f;
};

} // namespace capsule
