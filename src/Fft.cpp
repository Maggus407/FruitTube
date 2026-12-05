#include "Fft.h"

#include <cmath>
#include <utility>

namespace capsule
{

Fft::Fft (int maxSizeToUse)
    : maxSize (maxSizeToUse)
{
    twiddles.resize ((size_t) maxSize / 2);

    for (size_t k = 0; k < twiddles.size(); ++k)
    {
        const auto angle = -2.0 * 3.14159265358979323846 * (double) k / (double) maxSize;
        twiddles[k] = { (float) std::cos (angle), (float) std::sin (angle) };
    }
}

void Fft::transform (std::complex<float>* data, int size) const
{
    const auto n = (size_t) size;

    for (size_t i = 1, j = 0; i < n; ++i)
    {
        auto bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;

        if (i < j)
            std::swap (data[i], data[j]);
    }

    for (size_t len = 2; len <= n; len <<= 1)
    {
        const auto half = len / 2;
        const auto stride = (size_t) maxSize / len;

        for (size_t i = 0; i < n; i += len)
        {
            for (size_t k = 0; k < half; ++k)
            {
                const auto a = data[i + k];
                const auto b = data[i + k + half] * twiddles[k * stride];
                data[i + k] = a + b;
                data[i + k + half] = a - b;
            }
        }
    }
}

} // namespace capsule
