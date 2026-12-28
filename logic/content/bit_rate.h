// logic/content/bit_rate.h - the video's bits per second where no stream type says them: the file's size over its length, every player's one rule. Pure.
#pragma once

namespace pm::content {

// 0 = unknown: no size, or no length worth the name (a second or less)
constexpr double FileVideoBits(double bytes, double seconds)
{
    constexpr double kVideoShare = 0.9, kBits = 8, kLeastSeconds = 1;   // the video's share of the file; audio and the container are the rest
    return bytes > 0 && seconds > kLeastSeconds ? bytes * kBits / seconds * kVideoShare : 0;
}
constexpr double kLeastBits = 10000;   // a stream's own figure up to here is none

}  // namespace pm::content
