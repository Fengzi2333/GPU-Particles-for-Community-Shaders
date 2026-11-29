#include "../../CommunityShaders/src/Features/GPUParticlesCross.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <map>
using namespace GPUParticlesCross;
int main() {
  std::map<std::string, std::string> fields;
  unsigned warnings = 0;
  auto parse = [&] {
    return Parse(
        [&](const char *s, const char *k) -> const char * {
          auto i = fields.find(std::string(s) + "." + k);
          return i == fields.end() ? nullptr : i->second.c_str();
        },
        [&](const char *, const char *, const std::string &) {
          ++warnings;
        });
  };
  auto c = parse();
  assert(c.planeCount == 2 && c.maxPlaneCount == 32);
  fields = {{"CrossBillboard.PlaneCount", "-2"},
            {"CrossBillboard.MaxPlaneCount", "1"},
            {"CrossBillboard.AxisScale", "0,-1,nan"},
            {"Rotation.RandomAngleMin", "720"},
            {"Rotation.RandomAngleMax", "-360"}};
  c = parse();
  assert(c.planeCount == 1 && c.axisScale.x == 0 && c.axisScale.y == 1 && c.axisScale.z == 1);
  assert(c.randomMin < c.randomMax && warnings >= 3);
  fields = {{"CrossBillboard.PlaneCount", "16777217"}, {"CrossBillboard.MaxPlaneCount", "4294967295"}};
  c = parse();
  assert(c.planeCount == 2);
  fields = {{"CrossBillboard.AxisScale", "2,3,4,5"}};
  c = parse();
  assert(c.axisScale.x == 1 && c.axisScale.y == 1 && c.axisScale.z == 1);
  fields = {{"CrossBillboard.AxisScale", "2,3,4,"}};
  c = parse();
  assert(c.axisScale.x == 1 && c.axisScale.y == 1 && c.axisScale.z == 1);
  uint32_t n = 0;
  assert(CheckedInstances(100, 5, n) && n == 500);
  assert(!CheckedInstances(0xffffffffu, 2, n));
  uint32_t index = 0;
  assert(StateIndex(100, 100, 5, 10, index) && index == 10);
  assert(!StateIndex(99, 100, 5, 10, index));
  auto q = Euler({90, 0, 90});
  auto v = Rotate(q, {0, 1, 0});
  assert(std::abs(v.z - 1) < 1e-5);
  auto o = Offset({1, 2, 3}, 2, 0, 0, {1, 1, 1});
  assert(std::abs(o.x - 1) < 1e-6 && std::abs(o.z - 3) < 1e-6);
  auto a = VelocityOrientation({0, 0, 1}, {0, 0, 0, 1}, 0.0001f, false);
  auto b = VelocityOrientation({0, 0, -1}, a, 0.0001f, true);
  v = Rotate(b, {0, 0, 1});
  assert(v.z < -.999f);
  const auto nearAnti = VelocityOrientation({.001f, 0, -1}, a, .0001f, true);
  const auto nearAntiZ = Rotate(nearAnti, {0,0,1});
  assert(std::abs(nearAntiZ.x - .001f) < .0003f);
  auto zero = VelocityOrientation({0, 0, 0}, q, .0001f, true);
  assert(std::abs(zero.w - q.w) < 1e-5);
  Quaternion node;
  assert(NodeOrientation({0, 1, 0}, {0, 0, 1}, node));
  v = Rotate(node, {1, 0, 0});
  assert(v.y > .999f);
  assert(!StateIndex(101, 100, 5, 0xffffffffu, index));
  fields = {{"Orientation.Source", "unknown"}, {"Orientation.UpdateMode", "unknown"}, {"CrossBillboard.Arrangement", "unknown"}, {"Orientation.VelocityThreshold", "0"}};
  c = parse();
  assert(c.source == Source::World && c.updateMode == UpdateMode::Live && c.arrangement == 0 && c.threshold == .0001f);
  fields = {{"CrossBillboard.PlaneCount", "2.5"}, {"CrossBillboard.MaxPlaneCount", "0"}, {"CrossBillboard.AxisScale", "1,nan,3"}};
  c = parse();
  assert(c.planeCount == 2 && c.maxPlaneCount == 32 && c.axisScale.x == 1 && c.axisScale.y == 1 && c.axisScale.z == 3);
  assert(!NodeOrientation({0,0,0}, {0,0,1}, node));
  assert(!NodeOrientation({1,0,0}, {0,0,std::numeric_limits<float>::infinity()}, node));
  const auto tiny = Normalize(Vector{0,0,std::numeric_limits<float>::denorm_min()});
  assert(tiny.z == 1 && std::isfinite(tiny.z));
  static_assert(sizeof(State) == 32 && sizeof(EmitterData) == 128);
  std::cout << "{\"suite\":\"cross_cpu\",\"passed\":true}\n";
}
