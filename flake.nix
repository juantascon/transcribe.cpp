{
  description = "transcribe.cpp — C/C++ speech-to-text inference on the ggml runtime (CPU + Vulkan)";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/2786a2a72088ecf32aea5b3ec52099e6a7cff78f";

  outputs =
    { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;

      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];

      # Single source of truth for the version: include/transcribe.h (same rule
      # CMakeLists.txt follows).
      version =
        let
          lines = lib.splitString "\n" (builtins.readFile ./include/transcribe.h);
          num =
            field:
            let
              m = builtins.match ".*${field} +([0-9]+).*" (lib.findFirst (l: lib.hasInfix field l) "" lines);
            in
            if m == null then "0" else builtins.head m;
        in
        "${num "TRANSCRIBE_VERSION_MAJOR"}.${num "TRANSCRIBE_VERSION_MINOR"}.${num "TRANSCRIBE_VERSION_PATCH"}";

      # Vulkan is opt-in upstream (TRANSCRIBE_VULKAN defaults OFF) and needs
      # glslc at build time: ggml compiles its compute shaders through a nested
      # vulkan-shaders-gen ExternalProject, and find_package(Vulkan COMPONENTS
      # glslc) + find_package(SPIRV-Headers) must both resolve.
      mkTranscribe =
        pkgs:
        {
          vulkan ? true,
        }:
        pkgs.stdenv.mkDerivation {
          pname = "transcribe-cpp";
          inherit version;

          # `nix build path:.` copies the work tree verbatim, so a local
          # cmake build/ dir (with its CMakeCache.txt) would poison configure.
          src = lib.cleanSourceWith {
            src = self;
            filter =
              path: type:
              let
                base = baseNameOf (toString path);
              in
              lib.cleanSourceFilter path type
              && !(
                base == "build"
                || lib.hasPrefix "build-" base
                || builtins.elem base [
                  "target"
                  ".venv"
                  "result"
                ]
              );
          };

          strictDeps = true;

          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
          ]
          ++ lib.optional vulkan pkgs.shaderc;

          buildInputs = [
            pkgs.spirv-headers
          ]
          ++ lib.optionals vulkan [
            pkgs.vulkan-headers
            pkgs.vulkan-loader
          ];

          cmakeFlags = [
            (lib.cmakeBool "TRANSCRIBE_VULKAN" vulkan)
            # Unit tests + tools are developer surfaces, not part of the install.
            (lib.cmakeBool "TRANSCRIBE_BUILD_TESTS" false)
            (lib.cmakeBool "TRANSCRIBE_BUILD_TOOLS" false)
          ];

          # The example CLI and server are not covered by the install rules.
          postInstall = ''
            install -Dm755 bin/transcribe-cli $out/bin/transcribe-cli
            install -Dm755 bin/transcribe-server $out/bin/transcribe-server
          '';

          meta = {
            description = "Speech-to-text inference library and CLI on ggml${lib.optionalString vulkan " (Vulkan backend)"}";
            homepage = "https://github.com/handy-computer/transcribe.cpp";
            license = lib.licenses.mit;
            mainProgram = "transcribe-cli";
            platforms = systems;
          };
        };
    in
    {
      packages = lib.genAttrs systems (
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        {
          default = mkTranscribe pkgs { vulkan = true; };
          cpu = mkTranscribe pkgs { vulkan = false; };
        }
      );

      devShells = lib.genAttrs systems (
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        {
          default = pkgs.mkShell {
            packages = [
              pkgs.cmake
              pkgs.ninja
              pkgs.shaderc
              pkgs.spirv-headers
              pkgs.vulkan-headers
              pkgs.vulkan-loader
            ];

            # A hand-built `cmake -B build -DTRANSCRIBE_VULKAN=ON` needs the
            # Vulkan headers/loader and the SPIRV-Headers CMake config on the
            # search path; glslc comes from `shaderc` on PATH. The loader's dev
            # output carries the unversioned libvulkan.so find_library wants.
            shellHook = ''
              # Ninja, not make: portable (no /bin/sh assumptions in the sandboxed
              # environment) and what CI uses.
              export CMAKE_GENERATOR=Ninja
              export CMAKE_PREFIX_PATH=${
                lib.makeSearchPath "" [
                  pkgs.vulkan-headers
                  pkgs.vulkan-loader.dev
                  pkgs.spirv-headers
                ]
              }:''${CMAKE_PREFIX_PATH:-}
              echo "transcribe.cpp dev shell: cmake -B build -DTRANSCRIBE_VULKAN=ON"
            '';
          };
        }
      );

      formatter = lib.genAttrs systems (system: nixpkgs.legacyPackages.${system}.nixfmt);
    };
}
