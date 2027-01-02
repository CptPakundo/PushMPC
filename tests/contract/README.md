# tests/contract

One check file per `logic/` module, `platform/` interface and pure core header (hdr_curve: Veyra's HDR output curve as the core wires it; needs the engine tree, which the contract build requires), all built into the single `logic_test` program (`logic_test --module <name>`, `--list`). The big files (PushCoreGpu.cpp, PushMpcSettings.h) only shrink; `scripts/check-size.ps1` enforces it.

Local only, not a CI job: `scripts/check-kodi.cmd` parses the Kodi add-on's Windows sources (cl /Zs) against stub Kodi headers in `tests/kodistub`, written from the add-on's own use (not from Kodi); CI's kodi-addon workflow stays the proof. `pushcore_path_test` (tests/e2e/kodi_path_test.cpp) runs those same sources on the stub: a decoded picture's whole way through them.
