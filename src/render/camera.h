#pragma once

#include <DirectXMath.h>
#include <array>

namespace zzz {
struct CameraAxes {
    DirectX::XMVECTOR eye, right, up;

    CameraAxes()
    {
        using namespace DirectX;
        eye = XMVector3Normalize(XMVectorSet(.50f, .14f, .86f, 0));
        right = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), eye));
        up = XMVector3Cross(eye, right);
    }
};

inline float project(const std::array<float, 3>& p, DirectX::FXMVECTOR axis)
{
    using namespace DirectX;
    return XMVectorGetX(XMVector3Dot(XMVectorSet(p[0], p[1], p[2], 0), axis));
}
}
