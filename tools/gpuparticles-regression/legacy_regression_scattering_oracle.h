#pragma once
#include <algorithm>
#include <cmath>

// Independent double model of this fixture's authored 32x32 constant-depth
// prefix field. No production helper is called or copied. Both cascades contain
// the same texels; their normalized weights are composed as neutral/far/near.
namespace LegacyScatteringOracle {
inline double Coverage(double x,double y,double z,double width=32.,double height=32.,double layers=32.) {
    const double distance=std::min(std::min(x,1-x)*width/4.,std::min(y,1-y)*height/4.);
    const double xy=std::clamp(distance,0.,1.);
    const double depth=std::clamp(std::min(z,1-z)*layers,0.,1.);
    const double u=std::min(xy,depth);
    return u*u*(3.-2.*u);
}
inline double Compose(double nearT,double nearCoverage,double farT,double farCoverage) {
    return (1.-nearCoverage)*(1.-farCoverage)+(1.-nearCoverage)*farCoverage*farT+nearCoverage*nearT;
}
// Authored constant-density prefix: fractional receiver travel scales optical depth,
// then the two independent cascade coverages compose transmission and neutral light.
inline double UniformQuery(double x,double y,double z,double nearTau,double farTau,double width=32.,double height=32.,double layers=32.,bool reversed=false) {
    const double coverage=Coverage(x,y,z,width,height,layers),travel=reversed?1.-z:z;
    return Compose(std::exp(-std::min(80.,nearTau*travel)),coverage,std::exp(-std::min(80.,farTau*travel)),coverage);
}
template<class AuthoredOpticalDepth> inline double Reconstruct(double x,double y,double z,AuthoredOpticalDepth authored) {
    if(x<0||x>1||y<0||y>1||z<0||z>1)return 1.;
    const double gridX=x*32.-.5,gridY=y*32.-.5;
    const int left=static_cast<int>(std::floor(gridX)),top=static_cast<int>(std::floor(gridY));
    double opticalDepth=0.;
    for(int row=0;row<2;++row)for(int column=0;column<2;++column){
        const double horizontal=column?gridX-left:1.-(gridX-left);
        const double vertical=row?gridY-top:1.-(gridY-top);
        const int texel=std::clamp(left+column,0,31);
        opticalDepth+=horizontal*vertical*authored(texel,std::clamp(top+row,0,31));
    }
    const double sampled=std::exp(-opticalDepth),coverage=Coverage(x,y,z);
    const double nearShare=coverage,farShare=(1.-coverage)*coverage;
    const double neutralShare=(1.-coverage)*(1.-coverage);
    return neutralShare+(nearShare+farShare)*sampled;
}
inline double PublicQuery(double x,double y,double z,double transmission) {
    return Reconstruct(x,y,z,[&](int column,int){return column<16?-std::log(transmission):0.;});
}
inline double RampQuery(double x,double y,double z,double transmission) {
    return Reconstruct(x,y,z,[&](int column,int){return -std::log(transmission)*(.25+.75*(column+.5)/32.);});
}
// Integrate independently authored segment loss against the public spatial field.
// Midpoints are quadrature locations, not the historical discontinuous endpoint model.
template<class Transmission> inline double Analytical(double excluded,double length,Transmission q) {
    double weightSum=0.,weighted=0.;
    for(unsigned segment=0;segment<16;++segment){
        const double lower=segment/16.,upper=(segment+1)/16.;
        const double weight=q(lower)-q(upper);
        const double x=(excluded+length*(lower+upper)*.5)/100.;
        weightSum+=weight;weighted+=weight*PublicQuery(x,.5,.5,.25);
    }
    return weighted/weightSum;
}
inline double Noise() {
    const double dot=2.5*.06711056+2.5*.00583715;
    const double value=52.9829189*(dot-std::floor(dot));
    return value-std::floor(value);
}
inline double Integrated(bool publicQuery) {
    const double jitter=Noise();
    double normalization=0.,transmitted=0.;
    for(unsigned segment=0;segment<16;++segment){
        const double lower=std::pow(segment/16.,2),upper=std::pow((segment+1)/16.,2);
        const double location=lower+(upper-lower)*jitter;
        const double integral=std::exp(-.7*lower)-std::exp(-.7*upper);
        const double t=publicQuery?PublicQuery(location,.5,.5,.25):(location<.5?.25:1.);
        normalization+=integral;transmitted+=integral*t;
    }
    return transmitted/normalization;
}
}
