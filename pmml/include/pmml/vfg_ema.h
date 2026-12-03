// SPDX-License-Identifier: GPL-3.0-or-later
// VFG-EMA: NVIDIA's frame generation network (the FGXEMA32 weights inside its video frame generation library) as
// ONNX graphs built in memory (third_party/vfg-ema32), so it runs on any ONNX Runtime execution provider.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace pmml {

struct VfgEmaWeights;   // the weight table, read once and shared

// path: the library (.dll / .so) or a folder with it; UTF-8
std::shared_ptr<const VfgEmaWeights> vfgEmaLoadWeights(const std::string& path, std::string* err);
size_t vfgEmaTensorCount(const VfgEmaWeights& w);
// the table's tensor names and shapes, sorted by name (no values): a synthetic table of the same layout lets the graph
// builders be checked anywhere, without NVIDIA's weights
std::vector<std::pair<std::string, std::vector<int64_t>>> vfgEmaLayout(const VfgEmaWeights& w);

// the network size for a picture: the short side scaled to targetShort (never enlarged), padded to 32, centred
struct VfgEmaGeometry {
    int srcW = 0, srcH = 0, flowW = 0, flowH = 0, padW = 0, padH = 0, padL = 0, padR = 0, padT = 0, padB = 0;
};
VfgEmaGeometry vfgEmaGeometry(int width, int height, int targetShort);

// the all-ONNX graph pair: "backbone" (imgs_pad -> 4 feature maps) and "flowhead" (+ timestep -> flow, mask)
bool vfgEmaBuild(const VfgEmaWeights& w, const std::string& graph, int padW, int padH, std::vector<uint8_t>* out, std::string* err);

std::string sha256Hex(const void* data, size_t bytes);

}  // namespace pmml
