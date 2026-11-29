#pragma once
#include "GPUParticlesMeshGpu.h"
#include <cmath>

namespace GPUParticlesMesh::Opaque
{
    /** @brief Mesh-only b9 payload; native scene fog fields, not a sample of the background pixel. */
    struct FogData
    {
        Float4 parameters, nearColor, farColor;
        UInt4 publication; // CS render frame, valid, reserved, reserved
    };
    static_assert(sizeof(FogData) == 64 && offsetof(FogData, parameters) == 0 &&
        offsetof(FogData, nearColor) == 16 && offsetof(FogData, farColor) == 32 && offsetof(FogData, publication) == 48);

    /** @brief Maps named BSFogProperty distances to the existing Lighting VS fog equation.
     * This is a mathematical adapter, not a claim of byte-identical native CB capture.
     * Missing or invalid producers withdraw only fog; Opaque coverage remains one.
     */
    inline FogData BuildFogData(Float4 nearColor, Float4 farColor, float nearDistance,
        float farDistance, float power, float maximum, uint32_t renderFrame)
    {
        FogData result{};
        result.publication.x = renderFrame;
        const auto colorValid = [](Float4 color) {
            return std::isfinite(color.x) && std::isfinite(color.y) && std::isfinite(color.z) &&
                color.x >= 0 && color.y >= 0 && color.z >= 0;
        };
        if (!colorValid(nearColor) || !colorValid(farColor) || !std::isfinite(nearDistance) ||
            !std::isfinite(farDistance) || farDistance <= nearDistance || !std::isfinite(power) ||
            power < 0 || !std::isfinite(maximum) || maximum < 0 || maximum > 1) return result;
        const double distance = static_cast<double>(farDistance) - nearDistance;
        const float inverse = static_cast<float>(1.0 / distance);
        const float offset = static_cast<float>(static_cast<double>(nearDistance) / distance);
        if (!std::isfinite(inverse) || !std::isfinite(offset)) return result;
        result.parameters = {offset, inverse, power, maximum};
        result.nearColor = {nearColor.x, nearColor.y, nearColor.z, 0};
        result.farColor = {farColor.x, farColor.y, farColor.z, 0};
        result.publication.y = 1;
        return result;
    }
}
