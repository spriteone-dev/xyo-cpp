{
  description = "xyo+ — unified Scratch/TurboWarp runtime, IR analysis, optimizer, and AOT compiler";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
  };

  outputs =
    { self, nixpkgs }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
        "x86_64-darwin"
        "aarch64-darwin"
      ];
      forAllSystems = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
    in
    {
      packages = forAllSystems (
        pkgs:
        let
          lib = pkgs.lib;
          fs = lib.fileset;
          isLinux = pkgs.stdenv.hostPlatform.isLinux;
          useLlvm = !(isLinux && pkgs.stdenv.hostPlatform.isx86_64);
          jitBackend = if useLlvm then "llvm" else "native";

          plus = pkgs.stdenv.mkDerivation {
            pname = "xyo-plus";
            version = "1.3.7";

            src = fs.toSource {
              root = ./.;
              fileset = fs.unions [
                ./packages/plus
                ./packages/xyo-cpp
                ./packages/xyo-mir
                ./packages/optimizer
                ./packages/saikyo-fp
              ];
            };

            nativeBuildInputs = [
              pkgs.cmake
              pkgs.ninja
              pkgs.pkg-config
            ]
            ++ lib.optionals isLinux [
              pkgs.qt6.wrapQtAppsHook
            ]
            ++ lib.optionals useLlvm [
              pkgs.llvmPackages.llvm.dev
            ];

            buildInputs = [
              pkgs.zlib
              pkgs.curl
              pkgs.SDL2
              pkgs.librsvg
              pkgs.cairo
              pkgs.pango
              pkgs.fluidsynth
            ]
            ++ lib.optionals isLinux [
              pkgs.libGL
              pkgs.qt6.qtbase
              pkgs.qt6.qtdeclarative
            ]
            ++ lib.optionals useLlvm [
              pkgs.llvmPackages.llvm
              pkgs.zstd
              pkgs.libxml2
              pkgs.ncurses
            ];

            cmakeDir = "../packages/plus";

            cmakeFlags = [
              (lib.cmakeFeature "CMAKE_BUILD_TYPE" "Release")
              (lib.cmakeFeature "XYO_JIT_BACKEND" jitBackend)
              (lib.cmakeBool "XYO_BUILD_TESTS" false)
              (lib.cmakeBool "XYO_QT" isLinux)
            ]
            ++ lib.optionals useLlvm [
              (lib.cmakeFeature "XYO_LLVM_MODE" "config")
            ];

            installPhase = ''
              runHook preInstall
              install -Dm755 xyo "$out/bin/xyo"
              runHook postInstall
            '';

            meta = {
              description = "The unified xyo command — Scratch/TurboWarp runtime, IR analysis, static optimizer, and AOT compiler";
              homepage = "https://github.com/spriteone-dev/xyo-cpp";
              license = lib.licenses.mit;
              mainProgram = "xyo";
              platforms = systems;
            };
          };
        in
        {
          inherit plus;
          default = plus;
        }
      );

      apps = forAllSystems (pkgs: {
        plus = {
          type = "app";
          program = pkgs.lib.getExe self.packages.${pkgs.stdenv.hostPlatform.system}.plus;
        };
        default = self.apps.${pkgs.stdenv.hostPlatform.system}.plus;
      });

      devShells = forAllSystems (pkgs: {
        default = pkgs.mkShell {
          inputsFrom = [ self.packages.${pkgs.stdenv.hostPlatform.system}.plus ];
          packages = [
            pkgs.clang-tools
            pkgs.gdb
          ];
        };
      });
    };
}
