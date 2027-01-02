#!/bin/sh
# PushMPC Setup for Linux and macOS: the one command that sets PushMPC up for every player it finds, for your user
# only (no root, nothing outside your home folder). It finds your graphics card and your players, logs the engine
# Auto starts with (the same rules as the plugin's Auto: vsplugin backend.h), and runs the per-player installers:
#   install.sh        mpv, Flathub mpv, Celluloid, Haruna, SMPlayer, MPC-QT, the Jellyfin / Plex MPV shims,
#                     Jellyfin Desktop, Kodi (mpv as its external player), NVIDIA's Video Effects (Linux, licence step)
#   The folders named here lie in parts/, each with its manifest.txt: a part's files as a release has them (packaging/parts.py).
#   mpvnative/        PushMPC's native hook for the distro mpv (no VapourSynth; the same engines, Vulkan frames with no
#                     copy), when it activates in that mpv and carries this GPU's engine; else the VapourSynth route
#                     (never both)
#   pushmpc-vlc.sh    VLC 3 (native, Flathub, Snap), when this download has the VLC module (vlc/)
#   kodi/install.sh   the Kodi add-on, when this download has it (kodi/)
#   plex/             Plex desktop / HTPC from Flathub: PushMPC's filter in Plex's own player (LD_PRELOAD), when it
#                     passes its self-test there; plex/pushmpc-apps-linux.sh: Snap Plex / Plex HTPC, Flathub Stremio and
#                     Jellyfin Desktop, Stremio 4, Emby Theater (each self-tested through its own libmpv)
#   pmml              PushFlow (RIFE) on the GPU for the mpv route: ONNX Runtime and the EP for this GPU (TensorRT-RTX on an
#                     NVIDIA RTX card, OpenVINO on Intel, MIGraphX on AMD with ROCm installed) fetched by pmml's own
#                     fetch_runtime.py and ml-runtime-pin.json (official sources, SHA-256 checked), PushFlow's models from
#                     PushFPS's release (pinned), pmml's graphs from this download, into .../pushmpc/pmml (default on;
#                     --no-pmml declines it; needs python3)
#   content-runtime/  where PushFlow's runtime is not: the same ONNX Runtime alone, for the content model (tells drawn films from filmed ones)
#   macOS             Homebrew's pushmpc-setup (mpv, IINA) and the VLC module; the content model for IINA's bridge with
#                     its ONNX Runtime (pinned), into ~/Library/Application Support/PushMPC/pmml. Apple's chips only: an Intel
#                     Mac is told so at once, before anything is fetched
#   capture/          capture mode (pushmpc-capture) for players with no other route here: Flathub Celluloid, Stremio,
#                     Totem, Clapper, Dragon, Snap Plex (menu entries "<Player> with PushMPC"); browsers on request
#                     (sh ~/.local/share/pushmpc/capture/pushmpc-capture.sh enable firefox)
#   app/               the settings app: a menu entry on Linux, ~/Applications on a Mac. It uses the system's web view; when that
#                     is not there, setup prints the one command that installs it, and everything else works without
#
#   sh setup.sh [install]  [--yes] [--dry-run] [--flatpak ask|yes|no] [--nvidia-vfx ask|yes|no] [--no-pmml|--pmml]
#   sh setup.sh uninstall  [--keep-flatpak-mpv | --pmml | --only <ids>]   --pmml: only what the pmml action put in; --only: only these parts
#   sh setup.sh only <ids>   only these parts (a,b), as install sets them up (Homebrew's pushmpc-setup: Kodi)
#   sh setup.sh plan       the engine Auto starts with, per player route (no change)
#   sh setup.sh status
#   sh setup.sh update [--look]   the newest release: only the parts that changed are fetched; a part that does not work goes back (--look: only say what is new)
#   sh setup.sh repair|reinstall|remove|add <id>   one part alone (the ids: sh setup.sh status)
#   sh setup.sh pmml       only the PushFlow runtime (the same step as in install; uninstall removes it); on macOS the
#                          content model with its ONNX Runtime
#   sh setup.sh part install|uninstall <id>   one part's work, called by the component engine (parts.sh)
# Nothing is asked unless a download needs your yes: the Flathub mpv (Ubuntu / Debian mpv cannot run VapourSynth) and
# NVIDIA's Video Effects (NVIDIA's licence). Both are offered once in a terminal; --yes accepts both ahead, --flatpak /
# --nvidia-vfx answer each one. Without a terminal neither is downloaded. PUSHMPC_NO_VFG_WEIGHTS=1 skips the VFG-EMA
# weight table (about 450 MB download on AMD / Intel; Experimental), also under --yes.
# Every part, and every No (--no-pmml, --flatpak no, --nvidia-vfx no, or at a question), is recorded in
# ${XDG_DATA_HOME:-~/.local/share}/pushmpc/components-state.json: a part you said no to stays away at the next run, until
# you ask for it (--pmml, --flatpak yes, --nvidia-vfx yes). uninstall undoes it all. Tests: PUSHMPC_TEST_GPU="<vendor hex>:<device hex>:<name>" stands in for the graphics card, PUSHMPC_TEST_VULKAN
# for the Vulkan device name (empty: none), PUSHMPC_TEST_NVIDIA_DRIVER=1 for the proprietary driver;
# PUSHMPC_TEST_UNAME=Darwin|Linux for the OS, PUSHMPC_TEST_MAC_ARCH=arm64|x86_64 for the Mac's architecture.
set -u

action=install; verb=''; id=''; only=''; look=''
case ${1:-} in
    install|uninstall|status|plan|pmml) action=$1; shift ;;
    update) action=update; shift; [ "${1:-}" != --look ] || { look=--look; shift; } ;;
    repair|reinstall|remove|add) action=one; verb=$1; id=${2:?which part}; shift 2 ;;
    only) action=only; only=${2:?which parts}; shift 2 ;; part) action=part; verb=${2:-}; id=${3:-}; set -- ${PUSHMPC_PART_OPTS:-} ;;
esac
opts=''; choices=''; keep=''; yes=0; dry=0; nopmml=0
while [ $# -gt 0 ]; do
    case $1 in
        --flatpak|--nvidia-vfx)
            opts="$opts $1 $2"; p=flatpak-mpv; [ "$1" = --nvidia-vfx ] && p=nvidia-vfx
            case $2 in no) choices="$choices,$p=removed" ;; yes) choices="$choices,$p=wanted" ;; esac; shift 2 ;;
        --yes|-y) yes=1; opts="$opts --yes"; shift ;;
        --dry-run) dry=1; opts="$opts --dry-run"; shift ;;
        --keep-flatpak-mpv) keep=flatpak-mpv; shift ;;
        --only) only=$2; shift 2 ;;
        --no-pmml) nopmml=1; choices="$choices,pmml=removed"; shift ;;
        --pmml) choices="$choices,pmml=wanted"; shift ;;
        -h|--help) sed -n '2,/^set -u/p' "$0" | sed '$d'; exit 0 ;;
        *) [ $action = part ] || { echo "setup.sh: unknown option $1" >&2; exit 2; }; shift ;;   # a part gets the options of the script that started the run: one of install.sh's is not for it
    esac
done

here=$(cd "$(dirname "$0")" && pwd)
os=${PUSHMPC_TEST_UNAME:-$(uname -s)}
# an Intel Mac (not an Apple chip whose shell is translated): nothing is set up there, what an older version put in still comes out. The formula says the same words
if [ "$os" = Darwin ] && [ "${PUSHMPC_TEST_MAC_ARCH:-$(uname -m)}" = x86_64 ] && [ "$(sysctl -n sysctl.proc_translated 2>/dev/null)" != 1 ]; then
    case $action.$verb in uninstall.*|status.*|one.remove|part.uninstall) ;; *) echo "PushMPC needs a Mac with one of Apple's chips (M1 or newer); for an Intel Mac there is its upscaling plug-in for IINA, the .iinaplgz file at https://github.com/CptPakundo/PushMPC/releases/latest" >&2; exit 3 ;; esac
fi
models=pmml; [ "$os" = Darwin ] && models=content-model,mac-ml   # what the pmml action and uninstall --pmml are about
# started from inside a part (Homebrew's pushmpc-setup, the brew-setup part): the engine that runs it holds the store and has its own row
case $action in pmml|only|uninstall) [ -z "${PUSHMPC_PART_OPTS+x}" ] || exit 0 ;; esac
data=${XDG_DATA_HOME:-}; case $data in /*) ;; *) data=$HOME/.local/share ;; esac
[ "$os" = Darwin ] && [ -z "${XDG_DATA_HOME:-}" ] && data=$HOME/.local/share
pm=$data/pushmpc
plan=$pm/auto-plan.txt

say() { printf '%s\n' "$*"; }
have() { command -v "$1" >/dev/null 2>&1; }

# ------------------------------------------------------------------------------------------------ the graphics card
# gpu_vendor (hex, lower case), gpu_device, gpu_name; the one pushcore / the GPU engine would take: NVIDIA, AMD, Intel
detect_gpu() {
    gpu_vendor=''; gpu_device=''; gpu_name=''; gpu_src=''
    [ "${PUSHMPC_TEST_GPU:-}" = none ] && { gpu_src=PUSHMPC_TEST_GPU; return; }
    if [ -n "${PUSHMPC_TEST_GPU:-}" ]; then
        gpu_vendor=$(printf '%s' "$PUSHMPC_TEST_GPU" | cut -d: -f1 | tr 'A-F' 'a-f')
        gpu_device=$(printf '%s' "$PUSHMPC_TEST_GPU" | cut -d: -f2 | tr 'A-F' 'a-f')
        gpu_name=$(printf '%s' "$PUSHMPC_TEST_GPU" | cut -d: -f3-); gpu_src=PUSHMPC_TEST_GPU; return
    fi
    if [ "$os" = Darwin ]; then
        gpu_name=$(sysctl -n machdep.cpu.brand_string 2>/dev/null)
        case $gpu_name in *Apple*) gpu_vendor=106b ;; *) gpu_name=$(system_profiler SPDisplaysDataType 2>/dev/null | sed -n 's/^ *Chipset Model: //p' | head -n 1) ;; esac
        gpu_src=sysctl; return
    fi
    best=9
    for d in /sys/class/drm/card[0-9]*/device; do
        [ -r "$d/vendor" ] || continue
        v=$(sed 's/^0x//' "$d/vendor" | tr 'A-F' 'a-f'); dv=$(sed 's/^0x//' "$d/device" 2>/dev/null | tr 'A-F' 'a-f')
        # virtual display adapters (Hyper-V, QEMU, VMware, virtio, VirtualBox) are no GPU
        case $v in 10de) r=0 ;; 1002) r=1 ;; 8086) r=2 ;; 1414|1234|15ad|1af4|80ee) continue ;; *) r=8 ;; esac
        [ "$r" -lt "$best" ] || continue
        best=$r; gpu_vendor=$v; gpu_device=$dv; gpu_src=sysfs
    done
    [ -n "$gpu_vendor" ] || return 0
    if [ "$gpu_vendor" = 10de ] && have nvidia-smi; then gpu_name=$(nvidia-smi --query-gpu=name --format=csv,noheader 2>/dev/null | head -n 1); fi
    [ -n "$gpu_name" ] || { have lspci && gpu_name=$(lspci -mm -d "$gpu_vendor:$gpu_device" 2>/dev/null | head -n 1 | awk -F'"' '{ print $6 }'); }
    [ -n "$gpu_name" ] || gpu_name="PCI $gpu_vendor:$gpu_device"
}
# GENERATED by schema/gen.js from schema/auto/types.json, schema/auto/needs.json, schema/gpu.json - do not edit; edit the JSON and regenerate.
gpu_family() {   # of $gpu_vendor and $gpu_name
    n=$(printf '%s' "$gpu_name" | tr 'a-z' 'A-Z')
    case $gpu_vendor in
        ''|0000|1414) echo none; return ;;
        10de) case $n in
            *"RTX 50"*|*"BLACKWELL"*|*"RTX PRO"*) echo 'RTX 50'; return ;;
            *"RTX 40"*|*"ADA"*) echo 'RTX 40'; return ;;
            *"RTX 30"*|*"RTX A"*) echo 'RTX 30'; return ;;
            *"RTX 20"*|*"TITAN RTX"*|*"QUADRO RTX"*) echo 'RTX 20'; return ;;
            *"RTX"*) echo 'RTX 40'; return ;;
        esac ;;
        1002) case $(printf '%s' "$n" | sed -n 's/.*RX *\([0-9]*\).*/\1/p') in
            5[0-9][0-9][0-9]) echo 'RX 5000'; return ;;
            6[0-9][0-9][0-9]) echo 'RX 6000'; return ;;
            7[0-9][0-9][0-9]) echo 'RX 7000'; return ;;
            9[0-9][0-9][0-9]) echo 'RX 9000'; return ;;
        esac ;;
    esac
    case $gpu_vendor in
        10de) echo 'GTX' ;;
        1002) echo 'Radeon' ;;
        8086) echo 'Intel' ;;
        *) echo 'other GPU' ;;
    esac
}
nvidia_fg() {   # of a family: what NVIDIA's engine makes frames with, as Auto picks it; nothing: that engine is not for this card
    case $1 in
        'RTX 50'|'RTX 40') echo 'NVIDIA VFG' ;;
        'RTX 30') echo 'NVIDIA VFG* (* once it has passed its test on this card)' ;;
        'RTX 20') echo 'NVOF FG* (* once it has passed its test on this card)' ;;
    esac
}
# end of the generated tables
vulkan_device() {
    if [ -n "${PUSHMPC_TEST_VULKAN+x}" ]; then echo "$PUSHMPC_TEST_VULKAN"; return; fi
    have vulkaninfo || { echo ''; return; }
    vulkaninfo --summary 2>/dev/null | sed -n 's/^[[:space:]]*deviceName[[:space:]]*= //p' | grep -v -i 'llvmpipe\|lavapipe\|swiftshader' | head -n 1
}

# ------------------------------------------------------------------------------------------------ the plan
# the mpv route's engine by backend.h SelectBackend: nvidia (Linux: the Video Effects runtime through CUDA) on RTX with
# the proprietary driver and NVIDIA's files, apple on a Mac that offers VideoToolbox interpolation, ml when the pmml
# runtime is installed, else portable (the GPU engine on a Vulkan device, else the CPU)
make_plan() {
    detect_gpu
    fam=Apple; [ "$gpu_vendor" = 106b ] || fam=$(gpu_family)
    vk=$(vulkan_device)
    nvprop=0; [ -e /proc/driver/nvidia/version ] && nvprop=1
    [ -n "${PUSHMPC_TEST_NVIDIA_DRIVER:-}" ] && nvprop=$PUSHMPC_TEST_NVIDIA_DRIVER
    vfx=0; [ -d "$pm/nvidia-vfx" ] && vfx=1
    pmml=''; pushflow_there && pmml=$pm/pmml
    if [ -n "$pmml" ]; then interp="ml (PushFlow through pmml on ${vk:-the GPU})"
    elif [ -n "$vk" ]; then interp="portable GPU engine on $vk"
    else interp="portable CPU engine"; fi
    if [ "$os" = Darwin ]; then
        if [ "$fam" = Apple ]; then mpv="apple: VideoToolbox frame interpolation and super resolution (macOS 26 and newer; else the portable engine on Metal); ArtCNN upscaling in mpv"
        else mpv="portable: the GPU engine on Metal (MoltenVK), else the CPU engine"; fi
        nv='not on macOS'
    else
        fg=$(nvidia_fg "$fam")
        if [ -n "$fg" ] && [ "$nvprop" = 1 ]; then
            nv="offered: NVIDIA's Video Effects (RTX VSR, RTX Video HDR, frame generation) after you accept NVIDIA's licence"
            [ "$vfx" = 1 ] && nv='installed'
            mpv="nvidia: RTX Video Super Resolution, frame generation by $fg (NVIDIA's Video Effects runtime; until it is installed, and where that cannot run: $interp)"
        else
            if [ -n "$fg" ]; then nv="needs NVIDIA's proprietary driver (nouveau / NVK: the Vulkan path)"; else nv='not for this GPU'; fi
            if [ -n "$pmml" ]; then mpv="ml: PushFlow (RIFE) through pmml on ${vk:-the GPU}"
            elif [ -n "$vk" ]; then mpv="portable: the GPU engine on $vk (motion-compensated frame generation, NIS upscaling, scene-cut guard)"
            else mpv="portable: the CPU engine (about 2x at 1080p; no Vulkan device found)"; fi
        fi
    fi
    if [ "$os" = Darwin ]; then
        if have pushmpc-capture; then capture="available: pushmpc-capture for QuickTime Player, Infuse, browsers and other apps (pushmpc-capture --player <app>; macOS asks for the Screen Recording permission once)"
        else capture="comes with Homebrew's pushmpc (brew install pushmpc), for QuickTime Player, Infuse, browsers and other apps"; fi
    elif [ -x "$here/parts/capture/pushmpc-capture" ] || [ -x "$pm/capture/pushmpc-capture" ]; then
        capture="available for players with no other route (menu entries \"<Player> with PushMPC\"; X11, or your desktop's screen-capture portal on Wayland)"
    else
        capture="not in this download (capture/pushmpc-capture is missing)"
    fi
}
show_plan() {
    say "Graphics card: ${gpu_name:-none found} [${gpu_vendor:-?}:${gpu_device:-?}] (family $fam; from ${gpu_src:-nothing})"
    say "Vulkan device: ${vk:-none (or vulkaninfo not installed)}"
    say "Engine for mpv and mpv-based players: $mpv"
    say "Engine for VLC: the VLC module on the same engine (GPU engine, else CPU)"
    say "NVIDIA Video Effects: $nv"
    say "Capture mode: $capture"
}
write_plan() {
    [ "$dry" = 1 ] && return 0
    mkdir -p "$pm"
    { printf 'gpu=%s\ngpuVendor=%s\ngpuDevice=%s\nfamily=%s\nvulkan=%s\nmpv=%s\nnvidiaVfx=%s\npmml=%s\ncapture=%s\nos=%s\n' \
        "${gpu_name:-none}" "$gpu_vendor" "$gpu_device" "$fam" "$vk" "$mpv" "$nv" "$pmml" "$capture" "$os"; } > "$plan"
}

# ------------------------------------------------------------------------------------------------ players
list_players() {
    found=''
    add() { found="$found${found:+, }$1"; }
    have mpv && add mpv
    have flatpak && flatpak info io.mpv.Mpv >/dev/null 2>&1 && add 'mpv (Flathub)'
    for p in celluloid haruna smplayer mpc-qt kodi vlc stremio; do have "$p" && add "$p"; done
    [ -d /Applications/IINA.app ] && add IINA
    [ -d /Applications/VLC.app ] && add 'VLC (macOS)'
    if have flatpak; then
        for a in org.videolan.VLC tv.kodi.Kodi com.stremio.Stremio tv.plex.PlexDesktop tv.plex.PlexHTPC org.jellyfin.JellyfinDesktop; do flatpak info "$a" >/dev/null 2>&1 && add "$a (Flathub)"; done
    fi
    pt=$(plex_tarball_dir) && add "Plex ($pt)"
    have snap && snap list vlc >/dev/null 2>&1 && add 'vlc (Snap)'
    if have snap; then for s in plex-desktop plex-htpc emby-theater; do snap list "$s" >/dev/null 2>&1 && add "$s (Snap)"; done; fi
    if [ -d /opt/emby-theater ] || have emby-theater; then add 'Emby Theater'; fi
    say "Players found: ${found:-none}"
    # players with no PushMPC route here
    none=''
    for p in totem clapper dragon; do have "$p" && none="$none${none:+, }$p"; done
    [ -n "$none" ] && say "No plug-in route for: $none (capture mode covers them; or play through mpv)"
    return 0
}

# ------------------------------------------------------------------------------------------------ the per-player installers
vlc_plugin() { for f in "$here/parts/vlc/libpushmpc_plugin.so" "$here/parts/vlc/libpushmpc_plugin.dylib"; do [ -f "$f" ] && { echo "$f"; return; }; done; echo ''; }
vlc_found() { have vlc || [ -d /Applications/VLC.app ] || { have flatpak && flatpak info org.videolan.VLC >/dev/null 2>&1; } || { have snap && snap list vlc >/dev/null 2>&1; }; }
# the scripts themselves: what starts them is a link at the top of the install folder, so an exchange of parts/setup is all an update needs
do_setup() {
    [ -f "$here/parts/setup/setup.sh" ] || return 3
    [ "$dry" = 1 ] && return 0
    for f in "$pm/parts/setup/"*; do case $f in */manifest.txt) ;; *) ln -sfn "parts/setup/${f##*/}" "$pm/${f##*/}" || return 1 ;; esac; done
}
do_mpv_engine() { [ -f "$here/parts/mpvnative/pushmpc_hook.so" ] || return 3; }   # files only: native, plex and apps set players up with them
do_vlc() {
    vlc_found || return 3
    p=$(vlc_plugin)
    if [ -z "$p" ] || [ ! -f "$here/parts/vlc/pushmpc-vlc.sh" ]; then say "VLC: this download has no VLC module (vlc/): not changed"; return 3; fi
    say "VLC:"
    if [ "$dry" = 1 ]; then say "  would: sh pushmpc-vlc.sh install --plugin $p"; return 0; fi
    mkdir -p "$pm"; cp "$here/parts/vlc/pushmpc-vlc.sh" "$pm/pushmpc-vlc.sh"
    # the installer's hardware-decoding self-test (on by default) plays pushmpc-selftest.mkv from its own folder;
    # without the clip it skips the test and VLC keeps software decoding
    if [ -f "$here/parts/vlc/pushmpc-selftest.mkv" ]; then cp "$here/parts/vlc/pushmpc-selftest.mkv" "$pm/pushmpc-selftest.mkv"
    else say "  (no pushmpc-selftest.mkv in this download: the hardware-decoding self-test is skipped)"; fi
    out=$(sh "$pm/pushmpc-vlc.sh" install --plugin "$p" 2>&1); rc=$?
    printf '%s\n' "$out" | sed 's/^/  /'
    [ "$rc" = 0 ] || { say "  VLC's installer failed (exit $rc): VLC not changed"; return 1; }
}
# The distro mpv: PushMPC's native hook (mpvnative/: no VapourSynth needed) when it activates in this mpv, else the
# VapourSynth route (install.sh); never both in one mpv. The hook carries the same engines as the VapourSynth route
# (NVIDIA's engine and PushFlow as sidecar modules, the Vulkan GPU engine, the CPU engine; Auto picks at play time);
# when the engine this GPU should get is not in this download's hook, the VapourSynth route is taken instead.
# Vulkan decoding (hwdec=vulkan: frames straight into the Vulkan engine, no copy) when that engine is the one that
# runs: a Vulkan GPU without NVIDIA's engine and without PushFlow (PushFlow is measured against it on copied frames);
# NVDEC (hwdec=nvdec: CUDA frames into NVIDIA's engine, device to device) when NVIDIA's engine runs.
# The hook's own installer decides "installed" (active) or "installed-inactive" (exit 3: no build for this mpv's
# FFmpeg), which is undone again.
native_engine() {   # the engine Auto will run in the hook: nvidia, ml, vulkan, cpu
    case $fam in 'RTX 50'|'RTX 40'|'RTX 30'|'RTX 20') [ "$nvprop" = 1 ] && [ "$(uname -m)" = x86_64 ] && { echo nvidia; return; } ;; esac
    if pushflow_there || { [ "$nopmml" = 0 ] && [ -n "$(pmml_eps)" ] && have python3 && [ -f "$here/parts/pmml/fetch_runtime.py" ]; }; then echo ml; return; fi
    if [ -n "$vk" ]; then echo vulkan; else echo cpu; fi
}
do_native() {
    ni=$here/parts/mpvnative/pushmpc-native.sh; miss=3
    [ -f "$pm/mpvnative-installer/pushmpc-native.sh" ] && miss=1   # it ran here before: failing now is a failure, not "nothing for it here"
    [ -f "$ni" ] && have mpv || return $miss
    make_plan
    eng=$(native_engine); hw=auto-safe; need=''
    case $eng in
        nvidia) need=libpushmpc_engine_nvl.so; hw=nvdec ;;   # NVDEC's CUDA frames into NVIDIA's engine, device to device
        ml) need=libpushmpc_engine_ml.so ;;
        vulkan) hw=vulkan ;;
    esac
    if [ -n "$need" ] && [ ! -f "$here/parts/mpvnative/$need" ]; then
        say "mpv (native hook): this download's hook has no $need (the $eng engine): the VapourSynth route instead"; return $miss
    fi
    if [ "$dry" = 1 ]; then say "mpv (native hook): would try sh mpvnative/pushmpc-native.sh install --target native --hwdec $hw (engine: $eng)"; return 0; fi
    say "mpv (native hook):"
    mkdir -p "$pm/mpvnative-installer"; cp "$ni" "$pm/mpvnative-installer/pushmpc-native.sh"
    out=$(sh "$ni" install --from "$here/parts/mpvnative" --target native --hwdec "$hw" --json 2>"$pm/mpvnative-installer/install.log"); rc=$?
    sed 's/^/  /' "$pm/mpvnative-installer/install.log" | tail -n 5
    state=$(printf '%s\n' "$out" | sed -n 's/.*"target":"native".*"state":"\([^"]*\)".*/\1/p' | head -n 1)
    detail=$(printf '%s\n' "$out" | sed -n 's/.*"target":"native".*"detail":"\([^"]*\)".*/\1/p' | head -n 1)
    if [ "$rc" = 0 ] && [ "$state" = installed ]; then
        say "  the native hook is active in this mpv${detail:+ ($detail)}, engine: $eng${hw:+, hwdec $hw}: the VapourSynth route is not added to it"
    else
        say "  the native hook does not run in this mpv (${state:-exit $rc}${detail:+: $detail}): the VapourSynth route instead"
        sh "$ni" uninstall --target native >/dev/null 2>&1; rm -rf "$pm/mpvnative-installer"; return $miss
    fi
}
# the runtime candidates for this GPU, "<ONNX Runtime flavors> <EPs> <ncnn: 1/0>" ('-' = none), or nothing; Auto
# (pmml_cli auto, every candidate measured in its own process) then picks the one that does the most here
pmml_eps() {
    case $fam in
        'RTX 50'|'RTX 40'|'RTX 30'|'RTX 20') if [ "$nvprop" = 1 ]; then echo "core trt-rtx 0"; else echo "core webgpu 1"; fi ;;
        Intel) echo "core openvino,webgpu 1" ;;
        'RX 9000'|'RX 7000'|'RX 6000'|'RX 5000'|Radeon) if [ -d /opt/rocm ]; then echo "core,migraphx webgpu 1"; else echo "core webgpu 1"; fi ;;
        # any other GPU with Vulkan (GeForce GTX, nouveau / NVK, others): ncnn and ONNX Runtime's WebGPU EP (Dawn on Vulkan)
        none) ;;
        *) echo "core webgpu 1" ;;
    esac
}
macrt="$HOME/Library/Application Support/PushMPC/pmml"
linux_platform() { case $(uname -m) in aarch64|arm64) echo linux-arm64 ;; *) echo linux-x64 ;; esac; }   # as the pins name it
find_python() {   # a python3 that runs without asking: a Mac's /usr/bin/python3 is only a stub until the Command Line Tools are in
    [ "$os" = Darwin ] || { command -v python3; return; }
    for p in /opt/homebrew/bin/python3 /usr/local/bin/python3 python3; do
        c=$(command -v "$p" 2>/dev/null) || continue
        if [ "$c" = /usr/bin/python3 ] && ! xcode-select -p >/dev/null 2>&1; then continue; fi
        echo "$c"; return 0
    done
    return 1
}
# VFG-EMA (Experimental) for the in-process routes (Plex, Kodi): pmml looks for <runtime>/models/fgxema32.table first.
# Homebrew's formula cuts the table into its pkgshare (pushmpc-setup links it into ~/.local/share/pushmpc/pmml/models);
# linked from there. Nothing is downloaded here: a Mac without the formula has no table and VFG-EMA is not offered.
mac_vfg_table() {
    t="$macrt/models/fgxema32.table"
    [ -f "$t" ] && return 0
    b=''; command -v brew >/dev/null 2>&1 && b=$(brew --prefix 2>/dev/null)
    for s in "${b:-/nonexistent}/opt/pushmpc/share/pushmpc/pmml/models/fgxema32.table" "$HOME/.local/share/pushmpc/pmml/models/fgxema32.table"; do
        [ -f "$s" ] || continue
        if [ "$dry" = 1 ]; then say "  would: link the VFG-EMA (Experimental) weight table $s into $macrt/models"; return 0; fi
        mkdir -p "$macrt/models" && ln -sf "$s" "$t" && { miss=0; say "  VFG-EMA (Experimental) weight table linked into $macrt/models"; }
        return 0
    done
    return 0
}
# the ONNX Runtime that the content model runs in (pushmpc/content_model.h: CoreML on a Mac, else the processor), where no other part brings one:
# on a Mac, into a folder of its own with a link to the engine's content model (IINA's bridge and the other in-process routes look there), and on
# a Linux PC without PushFlow's runtime (no graphics card for it, refused, or not to be had), into the one pmml folder, without PushFlow's graphs: they are the mark by which the
# players take PushFlow. Without it the hand-built cues decide alone. The part's id is mac-ml on both: it stands in people's records
# swap_in <finished> <place>: a folder takes another's place by names alone, so a full disk does not matter; what lay there goes last, and comes back when that fails
swap_in() {
    rm -rf "$2.old"
    [ ! -d "$2" ] || mv "$2" "$2.old" || return 1
    mv "$1" "$2" || { [ ! -d "$2.old" ] || mv "$2.old" "$2"; return 1; }
    rm -rf "$2.old"
}
keep_file() { mkdir -p "${2%/*}" && { ln "$1" "$2" 2>/dev/null || cp "$1" "$2"; }; }   # the same file under a second name: no room, no time; a disk without links gets a copy
pushflow_there() { [ -f "$pm/pmml/graphs/addt.onnx" ] || [ -f "${PUSHMPC_DRY:-/dev/null}/pushflow" ]; }   # the second: a dry run has just said that it would set it up (parts.sh)
do_content_runtime() {
    miss=3   # 0 once something of ours is there
    if [ "$os" = Darwin ]; then
        rt=$macrt; src=parts/pmml; plat=osx-arm64; lib=ort/core/libonnxruntime.dylib
        mac_vfg_table   # first: it needs none of the downloads below, and their early returns would skip it
    else
        make_plan
        if pushflow_there; then return 3; fi   # the pmml part's: it brings the same runtime and more. That part goes first (schema/components.json); where it was refused, or could not be fetched, this one is all there is
        rt=$pm/pmml; src=parts/content-runtime; plat=$(linux_platform); lib=ort/core/libonnxruntime.so
    fi
    for need in $src/fetch_runtime.py $src/ml-runtime-pin.json; do
        [ -f "$here/$need" ] || { say "image model (animation detection): this download has no $need: not installed (the hand-built cues decide)"; return $miss; }
    done
    say "image model (animation detection): ONNX Runtime ($plat; checked by its pinned hash)"
    if [ "$dry" = 1 ]; then say "  would: python3 fetch_runtime.py --platform $plat --flavors core --out $rt$([ "$os" != Darwin ] || echo ", and link the content model into it")"; return 0; fi
    py=$(find_python) || { say "  needs python3 for the checked fetch$([ "$os" != Darwin ] || echo " (Homebrew's, or Apple's after xcode-select --install)"): not installed"; return 1; }
    [ -d "$pm/pmml/content-model" ] || { say "  the content model is not installed: the hand-built cues decide"; return 1; }
    mkdir -p "$rt"
    if [ "$os" = Darwin ]; then rm -rf "$rt/content-model"; ln -s "$pm/pmml/content-model" "$rt/content-model" || return 1; fi
    # ONNX Runtime: kept when the installed one is the pinned version for this system
    have_rt=$("$py" -I -c 'import json, sys; f = json.load(open(sys.argv[1])); print(f["platform"], f["ort"]["core"]["version"])' "$rt/fetched.json" 2>/dev/null)
    want_rt=$("$py" -I -c 'import json, sys; print(sys.argv[2], json.load(open(sys.argv[1]))["onnxruntime"]["core"]["version"])' "$here/$src/ml-runtime-pin.json" "$plat" 2>/dev/null)
    if [ -n "$have_rt" ] && [ "$have_rt" = "$want_rt" ] && [ -f "$rt/$lib" ]; then
        say "  ONNX Runtime $want_rt is already installed; files in $rt"; return 0
    fi
    say "  a download of about 160 MB, once"
    dl="$rt.download"; rm -rf "$rt.part"
    out=$("$py" -I "$here/$src/fetch_runtime.py" --pin "$here/$src/ml-runtime-pin.json" --platform "$plat" --out "$rt.part" --cache "$dl" --flavors core 2>&1); rc=$?
    printf '%s\n' "$out" | grep -E '^(ok|skip|::error)' | sed 's/^/  /'
    if [ "$rc" != 0 ] || [ ! -f "$rt.part/$lib" ]; then
        say "  ONNX Runtime was not installed: the hand-built cues decide"; rm -rf "$rt.part" "$dl"; return 1
    fi
    if ! { swap_in "$rt.part/ort" "$rt/ort" && mv "$rt.part/fetched.json" "$rt/fetched.json"; }; then
        say "  ONNX Runtime could not be put in its place: not installed"; rm -rf "$rt.part" "$dl"; return 1
    fi
    rm -rf "$rt.part" "$dl"
    say "  installed in $rt (the players find it there)"
}
# VFG-EMA frame generation (Experimental) on GPUs without NVIDIA's runtime (AMD, Intel, others): its weight table alone,
# cut from NVIDIA's frame-generation library in the pinned nvidia-vfx wheel (nvidia-vfx-fetch.sh --weights-table, SHA-256
# checked); the library and the wheel are deleted again. pmml finds the table in $pm/pmml/models/fgxema32.table.
vfg_ema_table() {
    t=$pm/pmml/models/fgxema32.table
    [ -f "$t" ] && return 0
    if [ "${PUSHMPC_NO_VFG_WEIGHTS:-0}" = 1 ]; then say "  VFG-EMA frame generation (Experimental): not set up (PUSHMPC_NO_VFG_WEIGHTS=1)"; return 0; fi
    [ -e "${PUSHMPC_NVIDIA_PROC:-/proc/driver/nvidia/version}" ] && return 0   # NVIDIA driver: install.sh's NVIDIA step
    [ -f "$pm/nvidia-vfx/nvvfx/libs/libnvVFXVideoFrameGeneration.so" ] && return 0   # NVIDIA's runtime already has it
    [ -x "$pm/pmml/pmml_cli" ] || return 0
    f=''; for c in "$pm/nvidia-vfx-fetch.sh" "$here/nvidia-vfx-fetch.sh" "$here/scripts/nvidia-vfx-fetch.sh"; do [ -f "$c" ] && { f=$c; break; }; done
    [ -n "$f" ] || return 0
    acc=''
    case " $opts " in
        *" --nvidia-vfx no "*) say "  VFG-EMA frame generation (Experimental): not set up, as chosen"; return 0 ;;
        *" --nvidia-vfx yes "*) acc=--accept-nvidia-license ;;
    esac
    [ "$yes" = 1 ] && acc=--accept-nvidia-license
    if [ "$dry" = 1 ]; then say "  would: sh $f --weights-table $t --pmml-cli $pm/pmml/pmml_cli $acc"; return 0; fi
    say "  VFG-EMA frame generation (Experimental): its weights come from NVIDIA's frame-generation library (about 450 MB"
    say "  download; only its weight table, about 190 MB, is kept)"
    # shellcheck disable=SC2086
    if sh "$f" --weights-table "$t" --pmml-cli "$pm/pmml/pmml_cli" $acc; then
        say "  VFG-EMA (Experimental) weights installed in $t"
    else
        say "  VFG-EMA (Experimental) not set up: the other frame generation is used; run setup.sh pmml again later"
    fi
    return 0
}
# the other parts' files in the pmml folder (the anime upscalers, the content model) over to $2: a refresh and a removal keep them. The model
# graphs among them (sr-*.onnx, pmml/scripts/anime_sr_graphs.py) came with this runtime and go with it. Not 0: one could not be kept, and the folder must stay
pmml_others() {
    for f in "$1/graphs/anime-sr/"* "$1/content-model/"*; do
        case $f in */sr-*.onnx) continue ;; esac
        [ ! -f "$f" ] || keep_file "$f" "$2${f#"$1"}" || return 1
    done
}
pmml_out() {   # a runtime out of the pmml folder, the other parts' files stay
    rm -rf "$pm/pmml.part" "$pm/pmml.old" "$pm/pmml.download"
    if mkdir -p "$pm/pmml.part" && pmml_others "$pm/pmml" "$pm/pmml.part" && swap_in "$pm/pmml.part" "$pm/pmml"; then rmdir "$pm/pmml" 2>/dev/null; return 0; fi
    say "The runtime stays: the files of the other parts beside it could not be kept (is the disk full?)"; rm -rf "$pm/pmml.part"; return 1
}
do_pmml() {
    make_plan
    sel=$(pmml_eps)
    if [ -z "$sel" ]; then say "PushFlow runtime: none for this GPU ($fam): the GPU engine interpolates"; return 3; fi
    py=$(command -v python3 || true)
    if [ -z "$py" ]; then say "PushFlow runtime: needs python3 for its fetch (not found): not installed"; return 1; fi
    for need in parts/pmml/fetch_runtime.py parts/pmml/ml-runtime-pin.json parts/pmml/runtime-pins.json parts/pmml/pmml-models.py parts/pmml/graphs/addt.onnx; do
        [ -f "$here/$need" ] || { say "PushFlow runtime: this download has no $need: not installed"; return 3; }
    done
    plat=$(linux_platform)
    # shellcheck disable=SC2086
    set -- $sel
    flv=$1; ep=$2; [ "$ep" = - ] && ep=''; extra=''
    [ "$3" = 1 ] && extra=--ncnn-models
    say "PushFlow runtime for $fam: ONNX Runtime ($flv)${ep:+ + $ep}${extra:+, the RIFE models for ncnn on Vulkan} and PushFlow's models (downloads of about 300 MB, checked by SHA-256)"
    if [ "$dry" = 1 ]; then say "  would: python3 fetch_runtime.py --platform $plat --flavors '$flv'${ep:+ --eps $ep} $extra --out $pm/pmml"; [ ! -d "${PUSHMPC_DRY:-}" ] || : > "$PUSHMPC_DRY/pushflow"; return 0; fi
    mkdir -p "$pm"; dl=$pm/pmml-download; rm -rf "$pm/pmml.part"
    out=$("$py" -I "$here/parts/pmml/fetch_runtime.py" --pin "$here/parts/pmml/ml-runtime-pin.json" --platform "$plat" --out "$pm/pmml.part" --cache "$dl" \
            --flavors "$flv" ${ep:+--eps "$ep"} $extra 2>&1); rc=$?
    printf '%s\n' "$out" | grep -E '^(ok|skip|fetch|cached|::error)' | sed 's/^/  /'
    if [ "$rc" != 0 ]; then
        say "  the fetch failed: PushFlow runtime not installed (the GPU engine interpolates)"; rm -rf "$pm/pmml.part" "$dl"; return 1
    fi
    # PushFlow's models (pushflow-fast / -quality with the grid and mask outputs) out of PushFPS's release zip; the ncnn
    # route needs them too: its network size and padding come from their settings (.onnx.txt, models.json)
    # (pmml-models.py, shared with Homebrew: the zip pin and the model rows are runtime-pins.json PushFlow, as the Windows Setup takes)
    if ! "$py" -I "$here/parts/pmml/pmml-models.py" "$pm/pmml.part/models" "$here/parts/pmml/runtime-pins.json" "$dl"
    then say "  PushFlow's models could not be taken from PushFPS's release: PushFlow runtime not installed"; rm -rf "$pm/pmml.part" "$dl"; return 1; fi
    # all of it, with the other parts' files and VFG-EMA's weight table (vfg_ema_table: a refresh does not download it again), or nothing
    t=models/fgxema32.table
    if ! { cp -R "$here/parts/pmml/graphs" "$pm/pmml.part/graphs" &&
           { [ ! -f "$here/parts/pmml/pmml_cli" ] || install -m 755 "$here/parts/pmml/pmml_cli" "$pm/pmml.part/pmml_cli"; } &&
           pmml_others "$pm/pmml" "$pm/pmml.part" && { [ ! -f "$pm/pmml/$t" ] || keep_file "$pm/pmml/$t" "$pm/pmml.part/$t"; } &&
           swap_in "$pm/pmml.part" "$pm/pmml"; }; then
        say "  its files could not all be laid down (is the disk full?): PushFlow runtime not installed, what was there stays"; rm -rf "$pm/pmml.part" "$dl"; return 1
    fi
    rm -rf "$dl"
    say "  PushFlow runtime installed in $pm/pmml (the mpv route's ml backend finds it there)"
    vfg_ema_table
    # Auto's measurement of every candidate at 1080p, in the background and at the lowest priority (other sizes are
    # measured the first time they play); PUSHMPC_NO_AUTOBENCH=1 skips it
    if [ -x "$pm/pmml/pmml_cli" ] && [ "${PUSHMPC_NO_AUTOBENCH:-0}" != 1 ]; then
        nc=''; [ -d "$pm/pmml/ncnn-models" ] && nc="--ncnn-models $pm/pmml/ncnn-models"
        # shellcheck disable=SC2086
        (nohup nice -n 19 "$pm/pmml/pmml_cli" auto --runtime "$pm/pmml" --cache "$pm/pmml" --size 1920x1080 --fps 23.976 --mult 5 $nc > "$pm/pmml/pmml-autobench-1920x1080.log" 2>&1 &)
        : > "$pm/pmml/pmml-autobench-1920x1080.started"
        say "  measuring PushFlow's options on this GPU in the background (a few minutes; log: $pm/pmml/pmml-autobench-1920x1080.log)"
    fi
}
# Plex desktop / Plex HTPC from Flathub, or as plain files (Plex's Snap unpacked by a distro package into /opt, or a
# folder given in PUSHMPC_PLEX_TARBALL_DIR; it needs Plex.sh there): PushMPC's filter inside Plex's own player through
# LD_PRELOAD (plex/, the installer self-tests it through Plex's libmpv). A target that does not pass is undone again.
# Snap Plex itself cannot take LD_PRELOAD: do_apps' C-plugin route, else capture mode's menu entry (do_capture).
plex_tarball_dir() {
    for d in "${PUSHMPC_PLEX_TARBALL_DIR:-}" /opt/plex-htpc /opt/plex-desktop /opt/plexhtpc /opt/plex /usr/lib/plex-htpc /usr/lib/plex-desktop; do
        [ -n "$d" ] && [ -f "$d/Plex.sh" ] && { printf '%s\n' "$d"; return 0; }
    done
    return 1
}
# Plex desktop / Plex HTPC from Flathub: PushMPC's filter inside Plex's own player through LD_PRELOAD (plex/, the
# installer self-tests it through Plex's libmpv in its sandbox). A target that does not pass is undone again. Snap Plex
# cannot take LD_PRELOAD: do_apps puts the filter into it as an mpv C plugin from its own mpv.conf instead (capture mode
# covers what neither route reaches: do_capture).
do_plex() {
    pi=$here/parts/plex/pushmpc-plex-linux.sh
    [ -f "$pi" ] || return 3
    tdir=$(plex_tarball_dir) || tdir=''
    fp=0
    if have flatpak && { flatpak info tv.plex.PlexDesktop >/dev/null 2>&1 || flatpak info tv.plex.PlexHTPC >/dev/null 2>&1; }; then fp=1; fi
    [ "$fp" = 1 ] || [ -n "$tdir" ] || return 3
    say "Plex${tdir:+ ($tdir)}:"
    if [ "$dry" = 1 ]; then say "  would: sh plex/pushmpc-plex-linux.sh install${tdir:+ --tarball-dir $tdir}"; return 0; fi
    for f in "$here/parts/mpvnative"/libpushmpc-avfilter-8.*.so "$here/parts/mpvnative"/libpushmpc_engine*.so "$here/parts/mpvnative"/SOURCES.txt "$here/parts/mpvnative"/pushmpc-nvvfx-selftest "$here/parts/mpvnative"/pmml_cli "$here/parts/mpvnative"/pushmpc_hook.so; do
        [ ! -f "$f" ] || ln -sfn "../mpvnative/${f##*/}" "$here/parts/plex/${f##*/}" || return 1   # its installer takes all from one folder
    done
    # set up before (an earlier download): out first, so this download's files go in (its installer keeps what is there)
    if [ -f "$pm/plex-installer/pushmpc-plex-linux.sh" ]; then plex_uninstall >/dev/null 2>&1; fi
    mkdir -p "$pm/plex-installer"; cp "$pi" "$pm/plex-installer/pushmpc-plex-linux.sh"
    if [ -n "$tdir" ]; then printf '%s\n' "$tdir" > "$pm/plex-installer/tarball-dir"; else rm -f "$pm/plex-installer/tarball-dir"; fi
    out=$(sh "$pi" install --from "$here/parts/plex" ${tdir:+--tarball-dir "$tdir"} --json 2>"$pm/plex-installer/install.log"); rc=$?
    sed 's/^/  /' "$pm/plex-installer/install.log" | tail -n 5
    on=0
    for t in desktop htpc tarball; do
        st=$(printf '%s\n' "$out" | sed -n "s/.*\"target\":\"$t\".*\"state\":\"\([^\"]*\)\".*/\1/p" | head -n 1)
        [ -n "$st" ] || continue
        case $st in
            installed) on=1; say "  Plex ($t): smoother motion inside Plex's own player${tdir:+$( [ "$t" = tarball ] && echo "; start it with plex-pushmpc")}" ;;
            refused|unsupported) say "  Plex ($t): not changed ($st)" ;;
            *) say "  Plex ($t): the self-test did not pass ($st): undone"; sh "$pi" uninstall --target "$t" ${tdir:+--tarball-dir "$tdir"} >/dev/null 2>&1 ;;
        esac
    done
    [ "$on" = 1 ] && return 0
    rm -rf "$pm/plex-installer"; [ "$rc" = 0 ] && return 3
    say "  Plex is not changed (exit $rc)"; return 1
}
plex_uninstall() {   # [<title> <folder that goes>] (off): every target, the folder Plex recorded at install
    td=''; [ -f "$pm/plex-installer/tarball-dir" ] && td=$(cat "$pm/plex-installer/tarball-dir")
    off "${1:-}" "${2:-}" "$pm/plex-installer/pushmpc-plex-linux.sh" uninstall ${td:+--tarball-dir "$td"}
}
# Players with their own libmpv (Snap Plex / Plex HTPC, Flathub Stremio and Jellyfin Desktop, Emby Theater as .deb /
# .rpm / Snap / Flatpak): PushMPC's filter inside each player's own libmpv (plex/pushmpc-apps-linux.sh: a C plugin from
# the player's mpv.conf in Snaps and for Emby Theater, LD_PRELOAD in Flatpaks). Each one is self-tested through that
# player's libmpv; one that does not pass is left unchanged, with the reason.
do_apps() {
    ai=$here/parts/apps/pushmpc-apps-linux.sh
    [ -f "$ai" ] && [ -f "$here/parts/mpvnative/pushmpc_hook.so" ] && [ -f "$here/parts/apps/pushmpc_preload.so" ] || return 3
    sh "$ai" status --json >/dev/null 2>&1; [ $? = 3 ] && return 3   # none of those players here
    say "Players with their own mpv (Snap Plex, Stremio, Jellyfin Desktop, Emby Theater):"
    if [ "$dry" = 1 ]; then say "  would: sh plex/pushmpc-apps-linux.sh install"; return 0; fi
    if [ -f "$pm/apps-installer/pushmpc-apps-linux.sh" ]; then sh "$pm/apps-installer/pushmpc-apps-linux.sh" uninstall >/dev/null 2>&1; fi
    mkdir -p "$pm/apps-installer"; cp "$ai" "$pm/apps-installer/pushmpc-apps-linux.sh"
    out=$(sh "$ai" install --from "$here/parts/mpvnative" --kit "$here/parts/apps" --json 2>"$pm/apps-installer/install.log")
    on=0
    for t in plex-snap plex-htpc-snap stremio-flatpak jellyfin-desktop-flatpak stremio emby emby-snap emby-flatpak; do
        st=$(printf '%s\n' "$out" | sed -n "s/.*\"target\":\"$t\".*\"state\":\"\([^\"]*\)\".*/\1/p" | head -n 1)
        dt=$(printf '%s\n' "$out" | sed -n "s/.*\"target\":\"$t\".*\"detail\":\"\([^\"]*\)\".*/\1/p" | head -n 1)
        [ -n "$st" ] || continue
        case $st in
            installed) on=1; say "  $t: smoother motion inside its own player" ;;
            *) say "  $t: not changed ($st: $(printf '%s' "$dt" | cut -c1-160))" ;;
        esac
    done
    [ "$on" = 1 ] || { rm -rf "$pm/apps-installer"; return 3; }
}
mac_kodi() { [ "$os" = Darwin ] && { [ -d /Applications/Kodi.app ] || [ -d "$HOME/Library/Application Support/Kodi" ]; }; }
do_kodi_addon() {
    [ -f "$here/parts/kodi/install.sh" ] || return 3
    have kodi || [ -d "$HOME/.kodi" ] || mac_kodi || { have flatpak && flatpak info tv.kodi.Kodi >/dev/null 2>&1; } || return 3
    say "Kodi add-on:"
    if [ "$dry" = 1 ]; then say "  would: sh kodi/install.sh install"; return 0; fi
    mkdir -p "$pm/kodi-installer"; cp -R "$here/parts/kodi/." "$pm/kodi-installer/"
    out=$(PUSHMPC_KODI_DIR="$pm/kodi-installer" sh "$pm/kodi-installer/install.sh" install 2>&1); rc=$?
    printf '%s\n' "$out" | sed 's/^/  /'
    [ "$rc" = 0 ] || { say "  the Kodi add-on's installer did not install it (exit $rc): Kodi keeps mpv as its external player"; return 1; }
}
# capture mode (capture/: pushmpc-capture and its launcher) for the players with no other route here: a menu entry
# "<Player> with PushMPC" each; browsers only on request (the launcher's enable). Undone by uninstall.
capture_players() {   # the launcher's keys of the players found here that PushMPC cannot plug into
    out=''
    if have flatpak; then
        flatpak info io.github.celluloid_player.Celluloid >/dev/null 2>&1 && out="$out celluloid"
        flatpak info com.stremio.Stremio >/dev/null 2>&1 && out="$out stremio"
    fi
    have stremio && case $out in *stremio*) ;; *) out="$out stremio" ;; esac
    for p in totem clapper dragon; do
        if have "$p" || { have flatpak && flatpak list --app --columns=application 2>/dev/null | grep -qi "$p"; }; then out="$out $p"; fi
    done
    # Plex: the Flathub one has its own route (do_plex); the Snap one gets do_apps' C-plugin route when its self-test
    # passes, and keeps this menu entry as the fallback
    if have snap && snap list plex-desktop >/dev/null 2>&1 && [ ! -d "$pm/plex-installer" ]; then out="$out plex"; fi
    printf '%s\n' "$out"
}
do_capture() {
    [ -x "$here/parts/capture/pushmpc-capture" ] && [ -f "$here/parts/capture/pushmpc-capture.sh" ] && [ -f "$here/parts/capture/pm_names.sh" ] || return 3
    list=$(capture_players)
    say "Capture mode:"
    if [ "$dry" = 1 ]; then say "  would: install capture/ into $pm/capture${list:+ and add menu entries for:$list}"; return 0; fi
    mkdir -p "$pm/capture"
    cp "$here/parts/capture/pushmpc-capture" "$pm/capture/pushmpc-capture" && chmod 755 "$pm/capture/pushmpc-capture"
    cp "$here/parts/capture/pushmpc-capture.sh" "$here/parts/capture/pm_names.sh" "$pm/capture/"
    if ! "$pm/capture/pushmpc-capture" --help >/dev/null 2>&1; then
        say "  pushmpc-capture does not start on this system (missing libraries?): no menu entries added"; return 0
    fi
    for p in $list; do sh "$pm/capture/pushmpc-capture.sh" enable "$p" | sed 's/^/  /'; done
    [ -n "$list" ] || say "  installed (no player without a route found; for a browser: sh $pm/capture/pushmpc-capture.sh enable firefox)"
}
# the settings app (app/: the program with its desktop entry and icon, or the Mac's bundle; their file names are the build's)
app_files() {   # $app = its name, $1 = the folder it lies in
    app=''; kind=desktop; [ "$os" = Darwin ] && kind=app
    for f in "$1"/*."$kind"; do [ -e "$f" ] && app=$(basename "$f" .desktop); done
}
web_view_command() {
    if have apt-get; then echo 'sudo apt install libwebkit2gtk-4.1-0 libayatana-appindicator3-1'
    elif have dnf; then echo 'sudo dnf install webkit2gtk4.1 libayatana-appindicator-gtk3'
    elif have pacman; then echo 'sudo pacman -S webkit2gtk-4.1 libayatana-appindicator'
    elif have zypper; then echo 'sudo zypper install libwebkit2gtk-4_1-0 libayatana-appindicator3-1'
    else echo "your package manager's WebKitGTK 4.1 for GTK 3"; fi
}
tray_library() { (PATH=$PATH:/sbin:/usr/sbin; ! have ldconfig || ldconfig -p | grep -q 'appindicator3\.so\.1'); }
do_app() {
    app_files "$here/parts/app"; [ -n "$app" ] || return 3
    say "Settings app:"
    case $app in *.app) to=$HOME/Applications/$app ;; *) to=$pm/app ;; esac
    if [ "$dry" = 1 ]; then say "  would: install it into $to"; return 0; fi
    # beside the old one, then in its place: one that runs keeps the files it has open
    rm -rf "$to.new"; mkdir -p "$(dirname "$to")"
    from=$here/parts/app; case $app in *.app) from=$from/$app ;; esac
    cp -R "$from" "$to.new" && swap_in "$to.new" "$to" || { say "  it could not be put into $to: what was there stays"; rm -rf "$to.new"; return 1; }
    case $app in *.app) mkdir -p "$pm/app"; ln -sfn "$to" "$pm/app/$app"; say "  installed: $to"; return 0 ;; esac   # the link: what an uninstall without the download takes out
    mkdir -p "$data/applications"
    sed "s|^Exec=.*|Exec=\"$to/$app\"|; s|^Icon=.*|Icon=$to/$app.png|" "$to/$app.desktop" > "$data/applications/$app.desktop"
    say "  installed: \"$(sed -n 's/^Name=//p' "$to/$app.desktop")\" in your desktop's menu"
    if have ldd && ldd "$to/$app" 2>/dev/null | grep -q 'not found'; then
        say "  it opens once your system's web view is there: $(web_view_command)"; say "  (PushMPC works in your players without it)"
    elif have timeout && ! why=$(timeout 30 "$to/$app" --check 2>&1); then say "  it did not open here: ${why:-no answer}"
    elif ! tray_library; then say "  its icon beside the clock needs your system's tray library: $(web_view_command)"; fi
}
do_mac() {
    if have pushmpc-setup; then say "mpv / IINA (Homebrew's pushmpc-setup):"; [ "$dry" = 1 ] && say "  would: pushmpc-setup install" || { pushmpc-setup install | sed 's/^/  /'; }
    else say "mpv / IINA: install PushMPC with Homebrew first (brew install pushmpc), then run this again"; return 3; fi
}

# ------------------------------------------------------------------------------------------------ taking a part out
# off <title> <folder that goes> <its installer> <arguments>: the part's own installer undoes it
off() {
    [ -z "$1" ] || say "$1:"; d=$2; f=$3; shift 3
    if [ -f "$f" ]; then out=$(sh "$f" "$@" 2>&1); rc=$?; printf '%s\n' "$out" | sed 's/^/  /'; case $rc in 0|3) ;; *) return 1 ;; esac; fi   # 3: that player is gone
    [ -z "$d" ] || rm -rf "$d"
}
undo_part() {
    case $1 in
        native) off "mpv (native hook)" "$pm/mpvnative-installer" "$pm/mpvnative-installer/pushmpc-native.sh" uninstall --target native ;;
        kodi-addon) export PUSHMPC_KODI_DIR="$pm/kodi-installer"; off "Kodi add-on" "$pm/kodi-installer" "$pm/kodi-installer/install.sh" uninstall ;;
        plex) plex_uninstall Plex "$pm/plex-installer" ;;
        apps) off "Players with their own mpv" "$pm/apps-installer" "$pm/apps-installer/pushmpc-apps-linux.sh" uninstall ;;
        setup|mpv-engine) ;;   # their files go with the package (the engine)
        vlc) off VLC "$pm/pushmpc-selftest.mkv" "$pm/pushmpc-vlc.sh" uninstall && rm -f "$pm/pushmpc-vlc.sh" ;;
        pmml) pmml_out && say "PushFlow runtime removed" ;;
        capture)
            for x in stop 'disable --all'; do [ -f "$pm/capture/pushmpc-capture.sh" ] && sh "$pm/capture/pushmpc-capture.sh" $x >/dev/null 2>&1; done
            rm -rf "$pm/capture"; say "Capture mode removed" ;;
        app)
            app_files "$pm/app"; case $app in *.app) rm -rf "$HOME/Applications/$app" ;; esac
            for f in "$data/applications"/*.desktop; do if [ -f "$f" ] && grep -qF "Exec=\"$pm/app/" "$f"; then rm -f "$f"; fi; done   # the entry that starts ours
            rm -rf "$pm/app"
            say "Settings app removed" ;;
        mac-ml)
            if [ "$os" = Darwin ]; then rm -rf "$macrt" "$macrt.part" "$macrt.download"; rmdir "$HOME/Library/Application Support/PushMPC" 2>/dev/null
            else pushflow_there || pmml_out || return 1; fi   # a card came later: the runtime there is the pmml part's
            say "ONNX Runtime of the animation detection removed" ;;
        brew-setup) ! have pushmpc-setup || pushmpc-setup uninstall | sed 's/^/  /' ;;
    esac
}

# ------------------------------------------------------------------------------------------------ actions
if [ "$action" = part ]; then
    case $id in
        setup|mpv-engine|native|kodi-addon|plex|apps|vlc|pmml|capture|app) do=do_$(printf '%s' "$id" | tr - _) ;;
        mac-ml) do=do_content_runtime ;; brew-setup) do=do_mac ;; *) do='' ;;
    esac
    case ${do:+$verb} in ask) exit 0 ;; install) $do; exit $? ;; uninstall) undo_part "$id"; exit $? ;; esac
    echo "setup.sh: no part '$id' or no verb '$verb'" >&2; exit 64
fi
[ "$action" = plan ] || . "$here/parts.sh"
case $action in
    plan) make_plan; show_plan; list_players ;;
    update)
        [ -f "$pm/setup.sh" ] || { echo "PushMPC is not set up here: sh setup.sh install" >&2; exit 1; }
        # shellcheck disable=SC2086
        here=$pm prog=$pm/pushmpc-components engine update $look ;;
    one)
        case $verb in remove) verb=uninstall ;; add) verb=install ;; esac
        engine run --op "$verb" --id "$id" --with-dependants ;;
    only) parts_install "${choices#,}" "$only" ;;
    pmml) parts_install "$(printf '%s' "$models" | sed 's/,/=wanted,/g')=wanted" "$models" ;;
    status)
        make_plan; show_plan; list_players
        engine list
        [ ! -f "$pm/install.sh" ] || sh "$pm/install.sh" status | sed 's/^/  /'
        ;;
    install)
        say "PushMPC Setup ($os)"
        make_plan; show_plan; list_players; say ''
        [ "$os" = Darwin ] || [ -f "$here/install.sh" ] || { echo "setup.sh: install.sh is missing (run setup.sh from the unpacked PushMPC folder)" >&2; exit 1; }
        parts_install "${choices#,}"; rc=$?   # not 0: a part failed (reported above, the others are done), or nothing could be recorded
        # the plan again: NVIDIA's files may have arrived in the meantime
        make_plan; write_plan
        say ''
        say "Auto starts with: $mpv"
        say "Plan saved in $plan. Remove everything with: sh $pm/setup.sh uninstall"
        # what this PC can do, timed once without a film: by itself, after this script has ended; it ends when a video is opened or it is done
        if [ "$dry" = 0 ] && [ -x "$pm/pushmpc-components" ]; then say 'This PC is being measured in the background, once'; nohup "$pm/pushmpc-components" measure --install-dir "$pm" </dev/null >/dev/null 2>&1 & fi
        exit $rc
        ;;
    uninstall)
        [ -z "$keep" ] || say "Flathub mpv kept, as chosen"
        case $choices in *,pmml=wanted*) only=$models ;; esac
        [ -z "$only" ] || { parts_remove "$keep" "$only"; exit $?; }
        parts_remove "$keep" || exit 1
        say "PushMPC Setup's changes are undone."
        ;;
esac

