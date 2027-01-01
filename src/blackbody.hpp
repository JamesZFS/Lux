#pragma once

#include "rgb.hpp"

namespace lux {

// Planck spectrum normalized to its wavelength peak, projected to linear sRGB.
RGB blackbodyRGB(double kelvin);

} // namespace lux
