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
    float edge; // -1 / +1 across the width of a line, used for soft edges
};

/** Holds the slices that are currently flying through the tunnel and turns them,
    together with the tunnel itself, into a triangle mesh. Pure geometry, no GPU code. */
class TunnelScene
{
public:
    static constexpr int maxSlices = 40; // fewer, clearly separated contours read crisper than a dense stack
    static constexpr float travelSeconds = 1.6f; // far end to camera at speed 1

    TunnelScene();

    /** Moves everything toward the viewer. Returns true when a new slice is due;
        the caller then fills the slice returned by pushSlice(). */
    bool advance (double seconds, float speed);

    /** Adds a slice at the far end of the tunnel and returns it for filling. */
    Slice& pushSlice (Mode mode);

    void clear();
    int getNumSlices() const { return count; }

    /** Builds the mesh. aspect = width / height, viewHeightPixels is used to keep
        distant lines at least about one pixel wide. */
    void build (float aspect, float viewHeightPixels,
                std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const;

    /** Screen radius (in units of half the view height) of the tunnel wall at
        depth 0 (far end) .. 1 (camera). */
    static float radiusAtDepth (float depth);

private:
    struct FlyingSlice
    {
        Slice slice;
        Mode mode = Mode::frequency;
        float depth = 0.0f;
    };

    const FlyingSlice& sliceAt (int age) const; // 0 = oldest

    std::vector<FlyingSlice> ring;
    int head = 0;  // index of the oldest slice
    int count = 0;

    float sinceLastSlice = 1.0f; // depth travelled since the last spawn
    float ringPhase = 0.0f;
};

} // namespace capsule
