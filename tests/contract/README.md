# tests/contract

One check file per `logic/` module, `platform/` interface and pure core header (hdr_curve: Veyra's HDR output curve as the core wires it; needs the engine tree, which the contract build requires), all built into the single `logic_test` program (`logic_test --module <name>`, `--list`). The big files (PushMpcFilter.cpp, PushCoreGpu.cpp, PushMpcAuto.h, PushMpcSettings.h, auto_test.cpp) only shrink; `scripts/check-size.ps1` enforces it.
