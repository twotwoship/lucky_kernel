#pragma once
#include <QtGlobal>

namespace CaptureRates {
// Uniform sampling intervals from the FPGA's 100 MHz integer divider.
inline constexpr quint32 Supported[] = {
    10000000U, 20000000U, 25000000U, 50000000U, 100000000U
};

constexpr bool isSupported(quint64 rate) {
    for (const auto supported : Supported)
        if (rate == supported) return true;
    return false;
}
}
