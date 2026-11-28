// SPIR-V of the portable GPU engine's compute shaders (engines/gpu/shaders), one uint32_t array per shader. Made by the
// pinned glslang (gpu-pins.json) with --vn kSpv_<name>; a build with -DPMVS_GLSLANG=<glslangValidator> makes them anew
// in the build folder, CI checks that these match.
#pragma once
#include <cstdint>
#include "pyr0.h"
#include "pyrdown.h"
#include "dedup.h"
#include "me.h"
#include "mefinal.h"
#include "mad.h"
#include "fbcheck.h"
#include "interp.h"
#include "nis.h"
#include "easu.h"
#include "rcas.h"
#include "pack.h"
#include "ofconv.h"
#include "blur.h"
// the held-drawing repair (cells, repair8, repair16): made by glslang at build time until checked in (CI)
#if __has_include("cells.h") && __has_include("repair8.h") && __has_include("repair16.h")
#include "cells.h"
#include "repair8.h"
#include "repair16.h"
#define PMVS_HAVE_REPAIR_SPV 1
#endif
// ContentDetect's GPU tap (tap.comp: the content library's packed cells and thumbnail)
#if __has_include("tap.h")
#include "tap.h"
#define PMVS_HAVE_TAP_SPV 1
#endif
// HUD Lock (hudupdate, hudweight, hudcompose: pushmpc/include/pushmpc/hud_lock.h): made by glslang at build time until
// checked in (CI's spv artifact); without them the lock is unavailable (Engine::Hud state 2)
#if __has_include("hudupdate.h") && __has_include("hudweight.h") && __has_include("hudcompose.h")
#include "hudupdate.h"
#include "hudweight.h"
#include "hudcompose.h"
#define PMVS_HAVE_HUD_SPV 1
#endif
