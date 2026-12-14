// pushmpc.Enhance, backend "nvidia": the HUD Lock kernels on their own, built with --fmad=false (nvl.cmake) so the
// GPU does the rule's multiplies and adds one by one, rounded as the CPU and the D3D12 passes round them.
#include <cstdint>
#include "nvl_hudlock_kernels.cuh"
