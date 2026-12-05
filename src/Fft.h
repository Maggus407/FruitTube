#pragma once

#include <complex>
#include <vector>

namespace capsule
{

/** In-place radix-2 FFT for any power-of-two size up to the one given at construction.
    No allocation after construction. */
class Fft
{
public:
    explicit Fft (int maxSize);

    /** Transforms the first size entries of data. size must be a power of two <= maxSize. */
    void transform (std::complex<float>* data, int size) const;

private:
    int maxSize;
    std::vector<std::complex<float>> twiddles; // for maxSize; smaller sizes skip entries
};

} // namespace capsule
