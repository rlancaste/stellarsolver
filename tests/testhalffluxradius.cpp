// SPDX-FileCopyrightText: 2026 Chris Madson
// SPDX-License-Identifier: GPL-2.0-or-later
#include "stellarsolver/sep/sep.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
using namespace SEP;

int main()
{
    constexpr int size = 119;
    std::vector<float> pixels(size * size);
    std::vector<float> mask(pixels.size(), 0);
    mask[size * 20 + 21] = 1;
    std::mt19937 rand(386);
    std::uniform_real_distribution<double> fractional(0., 1.);
    std::normal_distribution<double> noise(0., 4.);
    unsigned tested = 0, inside = 0, outside = 0;
    for (double sigma : {0.6, 1., 3., 6., 10., 30.})
        for (int trial = 0; trial < 16; ++trial)
        {
            const double x = fractional(rand) + (trial % 2 ? 59 : 2);
            const double y = fractional(rand) + (trial % 3 ? 57 : 4);
            for (int row = 0; row < size; ++row)
                for (int col = 0; col < size; ++col)
                {
                    const double dx = col - x, dy = row - y;
                    pixels[row * size + col] = 200 * std::exp(-(dx*dx + dy*dy)/(2*sigma*sigma)) + noise(rand);
                }
            sep_image im{pixels.data(), nullptr, nullptr, nullptr, SEP_TFLOAT, 0, 0, 0,
                         size, size, size, size, 0, SEP_NOISE_NONE, 1., 0};
            for (int masking : {0, 1})
            {
                im.mask = masking ? mask.data() : nullptr;
                im.mdtype = SEP_TFLOAT;
                for (int subpix : {1, 2, 5, 9})
                    for (double flux : {-1., 0., 1256.637 * sigma * sigma, 1e10})
                    {
                        std::array<double, 2> frac{0.5, .99}, original{};
                        short flag = 0;
                        double actual = 0;
                        const int regular = sep_flux_radius(&im, x, y, 50, 0, subpix, 0, &flux,
                                                            frac.data(), frac.size(), original.data(), &flag);
                        const int prefix = sep_half_flux_radius(&im, x, y, 50, subpix, flux, &actual);
                        if (regular != prefix || original[0] != actual)
                        {
                            fprintf(stderr, "Mismatch sigma %.2f subpix %d mask %d flux %.2f stock %.17g prefix %.17g\n",
                                    sigma, subpix, masking, flux, original[0], actual);
                            return 1;
                        }
                        ++tested;
                        if (!masking && actual < 9.375)
                            ++inside;
                        if (!masking && actual > 9.375)
                            ++outside;
                    }
            }
        }
    printf("%u exact statuses and HFRs, %u inside prefix and %u outside without a mask\n", tested, inside, outside);
    return inside && outside ? 0 : 1;
}
