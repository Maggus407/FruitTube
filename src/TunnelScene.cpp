#include "TunnelScene.h"

#include <algorithm>
#include <cmath>

namespace capsule
{

namespace
{
constexpr float pi = 3.14159265358979323846f;
constexpr float invSqrt2 = 0.70710678118654752440f;

// The capsule: a tube of radius 1 around the z axis with a rounded cap on each end.
constexpr float halfLength = 1.6f; // of the straight part
constexpr float capDepth = 0.7f;   // how far each cap bulges out
constexpr float focalLength = 2.6f;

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

// The history dims toward the back end and fades out completely just before it.
float ageFade (float age)
{
    return (1.0f - 0.5f * age) * (1.0f - smoothstep (0.7f, 1.0f, age));
}

Colour sliceColour (Mode mode, float age)
{
    const auto t = 1.0f - age;

    switch (mode)
    {
        case Mode::frequency: return mix ({ 0.50f, 0.22f, 1.00f }, { 0.25f, 0.95f, 1.00f }, t);
        case Mode::phase:     return mix ({ 0.05f, 0.65f, 0.55f }, { 0.95f, 1.00f, 0.35f }, t);
        case Mode::spikes:    return mix ({ 0.85f, 0.15f, 0.75f }, { 1.00f, 0.70f, 0.20f }, t);
    }

    return { 1.0f, 1.0f, 1.0f };
}

// A phase trace is a dense scribble; drawn at full strength, the stacked history
// would burn out to solid white.
float sliceOpacity (Mode mode)
{
    return mode == Mode::phase ? 0.4f : 1.0f;
}

float sliceThickness (Mode mode)
{
    return mode == Mode::phase ? 0.6f : 1.0f;
}

struct LinePoint
{
    float x, y;      // view units: half the view height = 1
    float alpha;
    float halfWidth; // view units
};

/** The camera with its trigonometry worked out once, for projecting many points. */
struct Projector
{
    explicit Projector (const Camera& camera)
        : cosYaw (std::cos (camera.yaw)), sinYaw (std::sin (camera.yaw)),
          cosPitch (std::cos (camera.pitch)), sinPitch (std::sin (camera.pitch)),
          distance (std::clamp (camera.distance, Camera::minDistance, Camera::maxDistance))
    {
    }

    ScreenPoint operator() (float x, float y, float z) const
    {
        // Turn the capsule (yaw around the vertical axis, then pitch), then step back from it.
        const auto x1 = x * cosYaw + z * sinYaw;
        const auto z1 = z * cosYaw - x * sinYaw;
        const auto y2 = y * cosPitch - z1 * sinPitch;
        const auto z2 = y * sinPitch + z1 * cosPitch;

        const auto scale = focalLength / std::max (distance - z2, 0.2f);
        return { x1 * scale, y2 * scale, scale };
    }

    // The reverse: the point at depth z that lands on the given screen position.
    bool unproject (float screenX, float screenY, float z, float& x, float& y) const
    {
        // Every point on the line of sight is (screenX, screenY, -focalLength) * s, seen from the viewer.
        const auto perStep = screenX * sinYaw - cosYaw * (screenY * sinPitch + focalLength * cosPitch);

        if (std::abs (perStep) < 1.0e-6f)
            return false;

        const auto s = (z - cosYaw * cosPitch * distance) / perStep;

        if (s <= 0.0f)
            return false;

        const auto x1 = screenX * s;
        const auto y2 = screenY * s;
        const auto z2 = distance - focalLength * s;
        const auto z1 = z2 * cosPitch - y2 * sinPitch;

        x = x1 * cosYaw - z1 * sinYaw;
        y = y2 * cosPitch + z2 * sinPitch;
        return true;
    }

    float cosYaw, sinYaw, cosPitch, sinPitch, distance;
};

/** Appends a polyline as a ribbon of triangles (two vertices per point). */
void addRibbon (const std::vector<LinePoint>& line, bool closed, Colour colour, float aspect,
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

        const auto nx = -ty * point.halfWidth;
        const auto ny = tx * point.halfWidth;

        vertices.push_back ({ (point.x + nx) / aspect, point.y + ny, colour.r, colour.g, colour.b, point.alpha, -1.0f, 0.0f });
        vertices.push_back ({ (point.x - nx) / aspect, point.y - ny, colour.r, colour.g, colour.b, point.alpha, 1.0f, 0.0f });
    }

    const auto segments = closed ? n : n - 1;

    for (int i = 0; i < segments; ++i)
    {
        const auto a = base + (std::uint32_t) (2 * i);
        const auto b = base + (std::uint32_t) (2 * ((i + 1) % n));

        indices.insert (indices.end(), { a, a + 1, b, a + 1, b + 1, b });
    }
}

/** Appends the solid area of a filled shape: its points come in pairs facing each other
    (i and n-1-i), and a band of two triangles joins each pair to the next. */
void addSheet (const std::vector<LinePoint>& line, Colour colour, float opacity, float aspect,
               std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices)
{
    const auto n = (std::uint32_t) line.size();

    if (n < 4)
        return;

    const auto base = (std::uint32_t) vertices.size();

    for (const auto& point : line)
        vertices.push_back ({ point.x / aspect, point.y, colour.r, colour.g, colour.b, opacity, 0.0f, 1.0f });

    for (std::uint32_t i = 0; i + 1 < n / 2; ++i)
    {
        const auto a = base + i;         // one side, this pair
        const auto b = base + n - 1 - i; // the other side, this pair

        indices.insert (indices.end(), { a, a + 1, b, a + 1, b - 1, b });
    }
}

/** Fine lines: about one to three pixels wide whatever the zoom, a little wider when nearer
    so depth still reads. Measured in pixels because a width that grows with the zoom turns
    a detailed outline into one thick glowing band. */
float lineHalfWidth (float scale, float viewHeightPixels, float thickness)
{
    const auto pixel = 2.0f / std::max (viewHeightPixels, 1.0f);
    return pixel * std::clamp (thickness * (0.62f + 0.25f * scale), 0.8f, 1.6f);
}
} // namespace

//==============================================================================
TunnelScene::TunnelScene()
{
    ring.resize ((size_t) maxSlices);

    constexpr auto mostPoints = (size_t) SliceAnalyzer::maxBands * 2;

    for (auto& flying : ring)
        flying.slice.points.reserve (mostPoints);

    live.slice.points.reserve (mostPoints);
    history.points.reserve (mostPoints);
    peak.points.reserve (mostPoints);
}

float TunnelScene::zAtAge (float age)
{
    return halfLength - 2.0f * halfLength * age;
}

ScreenPoint TunnelScene::project (float x, float y, float z, const Camera& camera)
{
    return Projector (camera) (x, y, z);
}

bool TunnelScene::unproject (float screenX, float screenY, float z, const Camera& camera, float& x, float& y)
{
    return Projector (camera).unproject (screenX, screenY, z, x, y);
}

void TunnelScene::clear()
{
    head = 0;
    count = 0;
    sinceLastSlice = 1.0f;
    live.slice.points.clear();
    history.points.clear();
    peak.points.clear();
}

const TunnelScene::FlyingSlice& TunnelScene::sliceAt (int index) const
{
    return ring[(size_t) ((head + index) % maxSlices)];
}

Slice& TunnelScene::liveSlice (Mode mode)
{
    live.mode = mode;
    return live.slice;
}

bool TunnelScene::advance (double seconds, float speed)
{
    const auto step = (float) std::clamp (seconds, 0.0, 0.1) * std::max (speed, 0.0f) / travelSeconds;

    for (int i = 0; i < count; ++i)
        ring[(size_t) ((head + i) % maxSlices)].age += step;

    while (count > 0 && sliceAt (0).age >= 1.0f)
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

    const auto& source = history.points.size() >= 2 ? history : live.slice;

    if (source.points.size() < 2)
        return false;

    // Leave a copy of the live shape behind; it drifts to the back from here on.
    if (count == maxSlices)
    {
        head = (head + 1) % maxSlices;
        --count;
    }

    auto& flying = ring[(size_t) ((head + count) % maxSlices)];
    ++count;

    flying.mode = live.mode;
    flying.age = sinceLastSlice;
    flying.slice.closed = source.closed;
    flying.slice.filled = source.filled;
    flying.slice.points.assign (source.points.begin(), source.points.end());
    return true;
}

void TunnelScene::build (const Camera& camera, float aspect, float viewHeightPixels,
                         std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const
{
    vertices.clear();
    indices.clear();

    aspect = std::max (aspect, 0.01f);
    const Projector project (camera);

    std::vector<LinePoint> line;
    line.reserve ((size_t) SliceAnalyzer::maxBands * 2);

    const auto add = [&] (float x, float y, float z, float alpha, float thickness)
    {
        const auto p = project (x, y, z);
        line.push_back ({ p.x, p.y, alpha, lineHalfWidth (p.scale, viewHeightPixels, thickness) });
    };

    const Colour wallColour { 0.35f, 0.45f, 0.75f };

    // Rails from the tip of the front cap along the tube to the tip of the back cap:
    // the four main directions, plus fainter diagonals.
    for (int rail = 0; rail < 8; ++rail)
    {
        const auto angle = (float) rail * pi / 4.0f;
        const auto strength = rail % 2 == 0 ? 0.20f : 0.09f;
        const auto c = std::cos (angle);
        const auto s = std::sin (angle);

        line.clear();
        constexpr int capSteps = 8;
        constexpr int tubeSteps = 6;

        for (int i = 0; i <= capSteps; ++i)
        {
            const auto t = 0.5f * pi * (float) i / (float) capSteps;
            add (c * std::sin (t), s * std::sin (t), halfLength + capDepth * std::cos (t), strength, 0.8f);
        }

        for (int i = 1; i < tubeSteps; ++i)
        {
            const auto age = (float) i / (float) tubeSteps;
            add (c, s, zAtAge (age), strength * (1.0f - 0.6f * age), 0.8f);
        }

        for (int i = capSteps; i >= 0; --i)
        {
            const auto t = 0.5f * pi * (float) i / (float) capSteps;
            add (c * std::sin (t), s * std::sin (t), -halfLength - capDepth * std::cos (t), strength * 0.4f, 0.8f);
        }

        addRibbon (line, false, wallColour, aspect, vertices, indices);
    }

    constexpr int ringPoints = 96;

    const auto addRing = [&] (float radius, float z, float alpha)
    {
        line.clear();

        for (int i = 0; i < ringPoints; ++i)
        {
            const auto angle = 2.0f * pi * (float) i / (float) ringPoints;
            add (radius * std::cos (angle), radius * std::sin (angle), z, alpha, 0.8f);
        }

        addRibbon (line, true, wallColour, aspect, vertices, indices);
    };

    // The two rims of the tube and one ring around each cap.
    addRing (1.0f, halfLength, 0.30f);
    addRing (1.0f, -halfLength, 0.14f);
    addRing (invSqrt2, halfLength + capDepth * invSqrt2, 0.12f);
    addRing (invSqrt2, -halfLength - capDepth * invSqrt2, 0.06f);

    // Rings travelling with the sound, so the capsule itself shows the motion.
    constexpr int numRings = 6;

    for (int k = 0; k < numRings; ++k)
    {
        const auto age = std::fmod ((float) k / (float) numRings + ringPhase, 1.0f);
        const auto fade = smoothstep (0.0f, 0.08f, age) * (1.0f - smoothstep (0.92f, 1.0f, age));
        addRing (1.0f, zAtAge (age), 0.20f * (1.0f - 0.6f * age) * fade);
    }

    // The sound. A filled shape is a dark solid sheet with a bright line around it; sheets
    // hide what was drawn before them, so everything goes from the far end to the near end.
    const auto frontZ = zAtAge (0.0f);
    const Colour sheetColour { 0.020f, 0.026f, 0.060f };

    const auto addFrontLine = [&] (const Slice& slice, Colour colour, float opacity, float thickness)
    {
        if (slice.points.size() < 2)
            return;

        line.clear();

        for (const auto& point : slice.points)
            add (point.x, point.y, frontZ, point.intensity * opacity, thickness);

        addRibbon (line, slice.closed, colour, aspect, vertices, indices);
    };

    const auto addSlice = [&] (const FlyingSlice& flying, float age, float thickness, bool sheet, bool outline)
    {
        const auto fade = ageFade (age) * sliceOpacity (flying.mode);

        if (fade <= 0.002f || flying.slice.points.size() < 2)
            return;

        const auto z = zAtAge (age);
        line.clear();

        // A fine line carries less light than a thick one, so quiet parts are lifted a little
        // to stay visible; silence (intensity 0) still draws nothing.
        for (const auto& point : flying.slice.points)
            add (point.x, point.y, z, std::pow (point.intensity, 0.6f) * fade, thickness * sliceThickness (flying.mode));

        // The sheet melts away together with its line at the back end.
        if (sheet && flying.slice.filled)
            addSheet (line, sheetColour, 0.9f * (1.0f - smoothstep (0.7f, 1.0f, age)), aspect, vertices, indices);

        if (outline)
            addRibbon (line, flying.slice.closed, sliceColour (flying.mode, age), aspect, vertices, indices);
    };

    // Everything on the front end. The scales go between the live sheet and its line,
    // so the shape cannot hide them.
    const auto addFront = [&]
    {
        addSlice (live, 0.0f, 1.6f, true, false);

        for (const auto& guide : guideLines)
            addFrontLine (guide, wallColour, 1.0f, 0.6f);

        addSlice (live, 0.0f, 1.6f, false, true);
        addFrontLine (peak, { 0.90f, 0.96f, 1.00f }, 0.7f, 0.6f);
    };

    // Seen from the front half, the front end is the near end; from behind it is the far end.
    if (std::cos (camera.yaw) >= 0.0f)
    {
        for (int i = 0; i < count; ++i)
            addSlice (sliceAt (i), sliceAt (i).age, 1.0f, true, true);

        addFront();
    }
    else
    {
        addFront();

        for (int i = count - 1; i >= 0; --i)
            addSlice (sliceAt (i), sliceAt (i).age, 1.0f, true, true);
    }
}

} // namespace capsule
