#!/usr/bin/env bash
# Static, minimal FFmpeg for inputstream.pushmpc (Linux/macOS): demuxers, video decoders, parsers, swscale.
# The add-on links it privately (-Bsymbolic, --exclude-libs), so it never clashes with the FFmpeg Kodi itself uses.
# Lists of pieces (HLS) too: every address is opened by Kodi's own file layer, so no protocol and no TLS library is built in. FFmpeg's list reader would refuse every web address then, before
# it asks anybody: patches/ffmpeg/hls-caller-opens.patch lets the caller decide. A new version: its sum below, and the patch has to fit, else this stops.
# Sound is Kodi's to decode; aac's decoder is here because FFmpeg cannot say what such a track is without it, and reads seven seconds of a transport stream for that, which a live one gives in seven seconds.
# usage: build-ffmpeg.sh <version> <prefix> [extra configure args]
set -euo pipefail
ver="$1"; prefix="$2"; shift 2
sum=b072aed6871998cce9b36e7774033105ca29e33632be5b6347f3206898e0756a   # of 8.1; licenceText of its COPYING.LGPLv2.1, for THIRD-PARTY-NOTICES.txt (tests/release_test.js): 749f03a5886beb4d1be889d90679193dc78b32d1530daff64b8296ab5f41e930
here=$(cd "$(dirname "$0")" && pwd)
work="$(mktemp -d)"
curl -fsSL --retry 3 -o "$work/ff.tar.xz" "https://ffmpeg.org/releases/ffmpeg-$ver.tar.xz"
if command -v sha256sum >/dev/null; then have=$(sha256sum "$work/ff.tar.xz"); else have=$(shasum -a 256 "$work/ff.tar.xz"); fi
[ "${have%% *}" = "$sum" ] || { echo "build-ffmpeg.sh: FFmpeg $ver is not the file this script knows (${have%% *})" >&2; exit 1; }
tar -xf "$work/ff.tar.xz" -C "$work"
cd "$work/ffmpeg-$ver"
GIT_CEILING_DIRECTORIES="$work" git apply "$here/../../../patches/ffmpeg/hls-caller-opens.patch"   # git is in every build's image, patch is not; the ceiling: never as a part of a checkout around it
grep -q "the caller opens every address itself" libavformat/hls.c
./configure --prefix="$prefix" --enable-static --disable-shared --enable-pic --disable-programs --disable-doc \
  --disable-autodetect --disable-everything --disable-avdevice --disable-avfilter --disable-swresample \
  --enable-avformat --enable-avcodec --enable-swscale --enable-protocol=file \
  --enable-demuxer=matroska,mov,mpegts,mpegps,avi,flv,ogg,asf,h264,hevc,m4v,ivf,mpegvideo,webm_dash_manifest,hls,mp3,webvtt \
  --enable-parser=h264,hevc,vp8,vp9,av1,mpeg4video,mpegvideo,vc1,aac,aac_latm,ac3,mpegaudio,dca,opus,flac,vorbis \
  --enable-decoder=h264,hevc,vp8,vp9,av1,mpeg1video,mpeg2video,mpeg4,msmpeg4v3,vc1,wmv3,theora,aac,aac_latm \
  --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,extract_extradata,vp9_superframe_split,av1_frame_split \
  "$@"
make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu)"
make install
