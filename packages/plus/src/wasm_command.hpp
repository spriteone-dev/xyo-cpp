#pragma once
#include <string>

struct WasmBuildOptions {
    std::string project;
    std::string destination;
    std::string scriptId;
    std::string manifest;
    std::string backend = "binaryen";
    int optimization = 1;
};

// Compile an eligible Scratch script to a standalone WebAssembly module.
// Returns a CLI process exit status.
int runWasmBuild(const WasmBuildOptions& opt);

// Compile Scratch scripts with the full-AOT compiler and write a JSON bundle
// ({version, format: "wasm-full-aot", scripts: [...]}) to opt.destination.
// Returns a CLI process exit status.
int runWasmFullAotBuild(const WasmBuildOptions& opt);
int cmdWasm(int argc, char** argv);
