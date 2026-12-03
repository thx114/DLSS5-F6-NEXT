// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <optional>
namespace input_camera {
struct Perspective {
    float nearView=0, farView=0, verticalFovRadians=0, projectionAspect=0;
    bool depthInverted=false;
    std::optional<float> metersPerViewUnit; // never inferred from a projection
};
// For an already authenticated centered perspective VP with a rigid view.
// deviceZ = a + b/clipW; visible clipW is a positive view-space distance.
inline std::optional<Perspective> FromProjection(const std::array<std::array<double,4>,4>& p) {
    double normX=0,normY=0,normW=0,dot=0;
    for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j)if(!std::isfinite(p[i][j]))return {};
    for(unsigned i=0;i<3;++i){normX+=p[i][0]*p[i][0];normY+=p[i][1]*p[i][1];
        normW+=p[i][3]*p[i][3];dot+=p[i][2]*p[i][3];}
    if(normX<1e-6||normY<1e-6||std::abs(normW-1)>2e-4)return {};
    const double a=dot/normW,b=p[3][2]-a*p[3][3];
    for(unsigned i=0;i<3;++i)if(std::abs(p[i][2]-a*p[i][3])>2e-5)return {};
    const double z0=-b/a,z1=b/(1-a);
    if(!std::isfinite(z0)||!std::isfinite(z1)||z0<=0||z1<=0||z0==z1)return {};
    Perspective c;
    c.depthInverted=z0>z1;c.nearView=static_cast<float>((std::min)(z0,z1));
    c.farView=static_cast<float>((std::max)(z0,z1));
    c.verticalFovRadians=static_cast<float>(2*std::atan(1/std::sqrt(normY)));
    c.projectionAspect=static_cast<float>(std::sqrt(normY/normX));
    if(!std::isfinite(c.farView)||c.nearView<=0||c.farView<=c.nearView)return {};
    return c;
}
struct Keys {const char *nearPlane,*farPlane,*verticalFov,*metersPerViewUnit;};
template<class Parameters> void Write(Parameters& p,const std::optional<Perspective>& camera,bool inverted,const Keys& keys) {
    // Reused parameter tables must not retain the previous source's camera.
    for(const auto* key:{keys.nearPlane,keys.farPlane,keys.verticalFov,keys.metersPerViewUnit})p.Erase(key);
    if(!camera||camera->depthInverted!=inverted)return;
    const auto& c=*camera;
    p.Set(keys.nearPlane,inverted?c.farView:c.nearView);
    p.Set(keys.farPlane,inverted?c.nearView:c.farView);
    p.Set(keys.verticalFov,c.verticalFovRadians);
    if(c.metersPerViewUnit)p.Set(keys.metersPerViewUnit,*c.metersPerViewUnit);
}
}
