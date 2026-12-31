set -euo pipefail
# the release's three archives, made here from the checkout: the source tarball, pmml's graphs, Plex for Mac
tgz="$RUNNER_TEMP/pushmpc-ci-src.tar.gz"
git archive --format=tar.gz --prefix=PushMPC-ci/ HEAD > "$tgz"
python3 -m venv "$RUNNER_TEMP/g" && "$RUNNER_TEMP/g/bin/python" -m pip install --disable-pip-version-check -q -c scripts/ci/shared/python-pins.txt onnx numpy
"$RUNNER_TEMP/g/bin/python" -I pmml/scripts/make_graphs.py --out "$RUNNER_TEMP/pmml-graphs" >/dev/null
gtgz="$RUNNER_TEMP/pmml-graphs-ci.tar.gz"; tar -czf "$gtgz" -C "$RUNNER_TEMP/pmml-graphs" .
ptgz="$RUNNER_TEMP/plexmac-ci.tar.gz"
# a clone of this repository, with Formula/pushmpc.rb pointed at them by the release's own script
git clone -q "$GITHUB_WORKSPACE" "$RUNNER_TEMP/tap-src"
python3 -I scripts/update-packages.py formula "$RUNNER_TEMP/tap-src/Formula/pushmpc.rb" --version "$(cat packaging/version.txt)-ci" \
  --src "$tgz" --src-url "file://$tgz" --pmml "$gtgz" --pmml-url "file://$gtgz" --plex "$ptgz" --plex-url "file://$ptgz"
git -C "$RUNNER_TEMP/tap-src" -c user.name=ci -c user.email=ci@localhost commit -q -am "formula for CI"
grep -n -E '^  (url|version|sha256) |resource "' "$RUNNER_TEMP/tap-src/Formula/pushmpc.rb"
# the README's commands, with the clone in place of the GitHub URL
brew tap CptPakundo/pushmpc "$RUNNER_TEMP/tap-src"
brew install --build-from-source --verbose CptPakundo/pushmpc/pushmpc   # the full name: Homebrew 6 trusts this formula
brew info CptPakundo/pushmpc/pushmpc | sed -n 1,3p
# as an Intel Mac reads the formula, now that the install has made it a trusted one (Homebrew 6 loads no other): one requirement that nothing satisfies, with the way that is there; this Mac has none of it
cat > "$RUNNER_TEMP/chip.rb" <<'RUBY'
read = -> { Formulary.factory("CptPakundo/pushmpc/pushmpc").requirements.select { |r| r.class.name.end_with?("AppleChipRequirement") } }
intel = ENV.fetch("HOMEBREW_PM_READ_AS") == "intel"
said = intel ? Homebrew::SimulateSystem.with(os: :sequoia, arch: :intel, &read) : read.call
abort "::error::the formula refuses an Apple chip" if !intel && said.any?
abort "::error::the formula takes an Intel Mac" if intel && (said.size != 1 || !said[0].fatal? || said[0].satisfied?)
abort "::error::the refusal names no way" if intel && !said[0].message.include?(".iinaplgz")
puts "read as #{intel ? "an Intel Mac: #{said[0].message}" : "this Mac: taken"}"
RUBY
for as in here intel; do HOMEBREW_PM_READ_AS=$as brew ruby "$RUNNER_TEMP/chip.rb"; done
if ! brew test --verbose --keep-tmp CptPakundo/pushmpc/pushmpc; then
  # brew test keeps vspipe's stderr and the plugin's log to itself (run 45942725916: exit 250
  # and nothing else): the kept test folder's PushMPC logs (HOME is that folder), then the formula's test clip
  # again through the same vspipe outside brew, with stderr, then fail
  echo "::group::brew test failed: its kept test folder"
  for d in $(ls -td /private/tmp/pushmpc-test-* 2>/dev/null | head -n 1); do
    echo "== $d"; find "$d" -maxdepth 4 | head -40
    find "$d" -path '*Logs/PushMPC*' -type f -exec sh -c 'echo "== $1"; tail -n 60 "$1" | cut -c1-400' _ {} \;
  done
  echo "::endgroup::"
  echo "::group::brew test failed: the formula's vspipe test, run directly"
  printf '%s\n' 'import vapoursynth as vs' 'core = vs.core' \
    'clip = core.std.BlankClip(format=vs.YUV420P8, width=320, height=240, length=24, fpsnum=24000, fpsden=1001)' \
    'clip = core.pushmpc.Enhance(clip, backend="portable", smoother="2")' 'clip.set_output()' > "$RUNNER_TEMP/t.vpy"
  export PUSHMPC_VS_LOG_DIR="$RUNNER_TEMP/brewlogs"; mkdir -p "$PUSHMPC_VS_LOG_DIR"
  rc=0; "$(brew --prefix vapoursynth)/bin/vspipe" --info "$RUNNER_TEMP/t.vpy" 2>&1 || rc=$?
  echo "vspipe exit $rc"
  tail -n 60 "$PUSHMPC_VS_LOG_DIR"/*.log 2>/dev/null | cut -c1-400 || true
  find "$(brew --prefix pushmpc)/" -name '*.dylib' -path '*vapoursynth*' -exec file {} \; 2>/dev/null | head -5
  for f in $(ls -t ~/Library/Logs/DiagnosticReports/*vspipe* ~/Library/Logs/DiagnosticReports/*python* 2>/dev/null | head -n 2); do echo "== $f"; head -c 6000 "$f"; echo; done
  echo "::endgroup::"
  # run 45951785336: exit 250, no output, no crash report, the plugin's log stops at "backend:
  # portable" (before the GPU engine's line): who ends the process, and MoltenVK's own account of the device
  echo "::group::who ends vspipe (lldb: exit / _exit / abort), MoltenVK at info level"
  sudo DevToolsSecurity -enable >/dev/null 2>&1 || true
  # Homebrew's bin/vspipe is not the Mach-O itself (run 45954913100: lldb "is not a valid executable"): a link
  # to Homebrew's environment wrapper script, which sets Python's paths and execs the real program. lldb goes
  # in front of that exec, so the program runs with the wrapper's environment.
  vs="$(brew --prefix vapoursynth)/bin/vspipe"; real=$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$vs")
  echo "vspipe: $vs -> $real: $(file -b "$real")"
  printf '%s\n' 'breakpoint set -n exit' 'breakpoint set -n _exit' 'breakpoint set -n abort' 'breakpoint set -n abort_with_payload' \
    run 'bt 50' 'register read rdi' > "$RUNNER_TEMP/lldb.cmds"
  printf '%s\n' 'bt 50' quit > "$RUNNER_TEMP/lldb-crash.cmds"
  if file -b "$real" | grep -q Mach-O; then
    set -- lldb --batch --source "$RUNNER_TEMP/lldb.cmds" --source-on-crash "$RUNNER_TEMP/lldb-crash.cmds" -- "$real"
  else
    # VapourSynth R79's vspipe is a Python script (#!.../libexec/bin/python; sys.exit(vapoursynth.vspipe())):
    # lldb runs its interpreter with the script (run 45957116784)
    echo "the script:"; sed -n 1,20p "$real"
    interp=$(sed -n '1s/^#![[:space:]]*//p' "$real" | awk '{print $1}')
    echo "interpreter: $interp -> $(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$interp"): $(file -b "$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$interp")")"
    # what vspipe() itself returns (exit 250 = a return of -6 or 250, or the process ended under it)
    perl -e 'alarm shift; exec @ARGV' 300 "$interp" -X faulthandler -c 'import sys; from vapoursynth import vspipe; sys.argv = ["vspipe", "--info", sys.argv[1]]; r = vspipe(); print("vspipe() returned", r, flush=True); sys.exit(0)' "$RUNNER_TEMP/t.vpy" 2>&1 | tail -n 20 || true
    set -- lldb --batch --source "$RUNNER_TEMP/lldb.cmds" --source-on-crash "$RUNNER_TEMP/lldb-crash.cmds" -- "$interp" "$real"
  fi
  MVK_CONFIG_LOG_LEVEL=3 perl -e 'alarm shift; exec @ARGV' 300 "$@" --info "$RUNNER_TEMP/t.vpy" 2>&1 | grep -v '^\s*$' | tail -n 150 | cut -c1-300 || true
  echo "::endgroup::"
  echo "::error::brew test failed (the formula's vspipe test; details above)"; exit 1
fi
# strict: the tap formula stays clean (0 problems; 28 were only warned about before, apple run 46004200809)
brew audit --formula cptpakundo/pushmpc/pushmpc || { echo "::error::brew audit found problems in the formula (see above)"; exit 1; }
brew list --verbose CptPakundo/pushmpc/pushmpc | sed -n 1,30p
# without the Plex for Mac archive the script leaves the resource out (a release whose macOS asset is missing)
cp Formula/pushmpc.rb "$RUNNER_TEMP/noplex.rb"
python3 -I scripts/update-packages.py formula "$RUNNER_TEMP/noplex.rb" --version "$(cat packaging/version.txt)-ci" --src "$tgz" --src-url "file://$tgz" --pmml "$gtgz" --pmml-url "file://$gtgz"
! grep -q 'resource "plex-mac"' "$RUNNER_TEMP/noplex.rb" && ruby -c "$RUNNER_TEMP/noplex.rb"
