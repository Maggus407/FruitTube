#include "TunnelScene.h"

#include <algorithm>
#include <cmath>

namespace capsule
{

namespace
{
constexpr float pi = 3.14159265358979323846f;

// Tunnel wall radius on screen at the far end and where it leaves past the camera.
constexpr float farRadius = 0.16f;
constexpr float nearRadius = 2.6f;

struct Colour
{
    float r, g, b;
};

Colour mix (Colour a, Colour b, float t)
{
    return { a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t };
}

float smoothstep (float edge0, float edge1, float x)
{
    const auto t = std::clamp ((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Fades shapes in at the far end and out as they pass the viewer.
float depthFade (float depth)
{
    return smoothstep (0.0f, 0.08f, depth) * (1.0f - smoothstep (0.72f, 1.0f, depth));
}

Colour sliceColour (Mode mode, float depth)
{
    switch (mode)
    {
        case Mode::frequency: return mix ({ 0.50f, 0.22f, 1.00f }, { 0.25f, 0.95f, 1.00f }, depth);
        case Mode::phase:     return mix ({ 0.05f, 0.65f, 0.55f }, { 0.95f, 1.00f, 0.35f }, depth);
        case Mode::spikes:    return mix ({ 0.85f, 0.15f, 0.75f }, { 1.00f, 0.70f, 0.20f }, depth);
    }

    return { 1.0f, 1.0f, 1.0f };
}

// A phase trace is a dense scribble; drawn at full strength, ninety of them stacked
// would burn out to solid white.
float sliceOpacity (Mode mode)
{
    return mode == Mode::phase ? 0.2f : 1.0f;
}

float sliceThickness (Mode mode)
{
    return mode == Mode::phase ? 0.6f : 1.0f;
}

struct LinePoint
{
    float x, y;  // view units: half the view height = 1
    float alpha;
};

/** Appends a polyline as a ribbon of triangles (two vertices per point). */
void addRibbon (const std::vector<LinePoint>& line, bool closed, float halfWidth, Colour colour, float aspect,
                std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices)
{
    const auto n = (int) line.size();

    if (n < 2)
        return;

    const auto base = (std::uint32_t) vertices.size();

    for (int i = 0; i < n; ++i)
    {
        const auto& previous = line[(size_t) (closed ? (i + n - 1) % n : std::max (i - 1, 0))];
        const auto& next = line[(size_t) (closed ? (i + 1) % n : std::min (i + 1, n - 1))];
        const auto& point = line[(size_t) i];

        auto tx = next.x - previous.x;
        auto ty = next.y - previous.y;
        const auto length = std::sqrt (tx * tx + ty * ty);

        if (length > 1.0e-6f)
        {
            tx /= length;
            ty /= length;
        }
        else
        {
            tx = 1.0f;
            ty = 0.0f;
        }

        const auto nx = -ty * halfWidth;
        const auto ny = tx * halfWidth;

        vertices.push_back ({ (point.x + nx) / aspect, point.y + ny, colour.r, colour.g, colour.b, point.alpha, -1.0f });
        vertices.push_back ({ (point.x - nx) / aspect, point.y - ny, colour.r, colour.g, colour.b, point.alpha, 1.0f });
    }

    const auto segments = closed ? n : n - 1;

    for (int i = 0; i < segments; ++i)
    {
        const auto a = base + (std::uint32_t) (2 * i);
        const auto b = base + (std::uint32_t) (2 * ((i + 1) % n));

        indices.insert (indices.end(), { a, a + 1, b, a + 1, b + 1, b });
    }
}

float lineHalfWidth (float radius, float viewHeightPixels, float thickness)
{
    const auto pixel = 2.0f / std::max (viewHeightPixels, 1.0f);
    return std::clamp (thickness * (0.004f + 0.007f * radius), 0.9f * pixel, 0.035f);
}
} // namespace

//==============================================================================
TunnelScene::TunnelScene()
{
    ring.resize ((size_t) maxSlices);

    for (auto& flying : ring)
        flying.slice.points.reserve (512);
}

float TunnelScene::radiusAtDepth (float depth)
{
    // Exponential growth: every shape zooms toward the viewer at a constant rate.
    return farRadius * std::pow (nearRadius / farRadius, depth);
}

void TunnelScene::clear()
{
    head = 0;
    count = 0;
    sinceLastSlice = 1.0f;
}

const TunnelScene::FlyingSlice& TunnelScene::sliceAt (int age) const
{
    return ring[(size_t) ((head + age) % maxSlices)];
}

bool TunnelScene::advance (double seconds, float speed)
{
    const auto step = (float) std::clamp (seconds, 0.0, 0.1) * std::max (speed, 0.0f) / travelSeconds;

    for (int i = 0; i < count; ++i)
        ring[(size_t) ((head + i) % maxSlices)].depth += step;

    while (count > 0 && sliceAt (0).depth >= 1.0f)
    {
        head = (head + 1) % maxSlices;
        --count;
    }

    ringPhase = std::fmod (ringPhase + step, 1.0f);
    sinceLastSlice += step;

    constexpr float spacing = 1.0f / (float) maxSlices;

    if (sinceLastSlice < spacing)
        return false;

    sinceLastSlice = std::min (sinceLastSlice - spacing, spacing);
    return true;
}

Slice& TunnelScene::pushSlice (Mode mode)
{
    if (count == maxSlices)
    {
        head = (head + 1) % maxSlices;
        --count;
    }

    auto& flying = ring[(size_t) ((head + count) % maxSlices)];
    ++count;

    flying.mode = mode;
    flying.depth = 0.0f;
    flying.slice.points.clear();
    return flying.slice;
}

void TunnelScene::build (float aspect, float viewHeightPixels,
                         std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const
{
    vertices.clear();
    indices.clear();

    aspect = std::max (aspect, 0.01f);
    std::vector<LinePoint> line;
    line.reserve (512);

    const Colour wallColour { 0.35f, 0.45f, 0.75f };

    // Rails along the tunnel: the four main directions, plus fainter diagonals.
    for (int rail = 0; rail < 8; ++rail)
    {
        const auto angle = (float) rail * pi / 4.0f;
        const auto strength = rail % 2 == 0 ? 0.20f : 0.09f;

        line.clear();
        constexpr int steps = 16;

        for (int i = 0; i <= steps; ++i)
        {
            const auto depth = (float) i / (float) steps;
            const auto radius = radiusAtDepth (depth);
            line.push_back ({ radius * std::cos (angle), radius * std::sin (angle), strength * (0.3f + 0.7f * depth) });
        }

        addRibbon (line, false, lineHalfWidth (0.4f, viewHeightPixels, 0.8f), wallColour, aspect, vertices, indices);
    }

    // Rings travelling with the sound, so the tunnel itself shows the motion.
    constexpr int numRings = 9;
    constexpr int ringPoints = 96;

    for (int k = 0; k < numRings; ++k)
    {
        const auto depth = std::fmod ((float) k / (float) numRings + ringPhase, 1.0f);
        const auto radius = radiusAtDepth (depth);
        const auto alpha = 0.30f * depthFade (depth);

        line.clear();

        for (int i = 0; i < ringPoints; ++i)
        {
            const auto angle = 2.0f * pi * (float) i / (float) ringPoints;
            line.push_back ({ radius * std::cos (angle), radius * std::sin (angle), alpha });
        }

        addRibbon (line, true, lineHalfWidth (radius, viewHeightPixels, 0.8f), wallColour, aspect, vertices, indices);
    }

    // The sound itself, far slices first so near ones are drawn on top.
    for (int age = count - 1; age >= 0; --age)
    {
        const auto& flying = sliceAt (age);
        const auto radius = radiusAtDepth (flying.depth);
        const auto fade = depthFade (flying.depth) * (0.35f + 0.65f * flying.depth) * sliceOpacity (flying.mode);

        if (fade <= 0.002f || flying.slice.points.size() < 2)
            continue;

        line.clear();

        for (const auto& point : flying.slice.points)
            line.push_back ({ point.x * radius, point.y * radius, point.intensity * fade });

        addRibbon (line, flying.slice.closed, lineHalfWidth (radius, viewHeightPixels, sliceThickness (flying.mode)),
                   sliceColour (flying.mode, flying.depth), aspect, vertices, indices);
    }
}

} // namespace capsule
