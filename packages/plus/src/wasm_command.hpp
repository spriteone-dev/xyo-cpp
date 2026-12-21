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
int cmdWasm(int argc, char** argv);
