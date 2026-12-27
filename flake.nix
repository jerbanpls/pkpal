{
  description = "PKPal: native Linux launcher and runtime";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs = { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs { inherit system; };
      inherit (pkgs) lib;
      version = (builtins.fromTOML (builtins.readFile ./launcher/app/Cargo.toml)).package.version;

      # Pinned Ryubing checkout for the offline Maxwell -> SPIR-V shader translator (.github/workflows/release.yml).
      ryubingSrc = pkgs.fetchzip {
        url = "https://git.ryujinx.app/projects/Ryubing/archive/a82350bb774f70fcbd41c9987bf67a3775409963.tar.gz";
        hash = "sha256-PrfT+5BKYIe4+3xRkQtIBloF4r20jXdepBJlyNqJS9I=";
      };

      # Pinned third-party sources from runtime/cmake/gfx_deps.cmake for offline Nix builds.
      gfxDeps = {
        sdl3 = pkgs.fetchurl {
          url = "https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz";
          sha256 = "9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3";
        };
        vulkan_headers = pkgs.fetchurl {
          url = "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.363.0.zip";
          sha256 = "f4be95220ff0ee0b1c620301ff4fe9ae48592d71f4c30f2d5c571351a153ae81";
        };
        volk = pkgs.fetchurl {
          url = "https://github.com/zeux/volk/archive/refs/tags/vulkan-sdk-1.4.363.0.zip";
          sha256 = "889b90fdcbe9cee7b118339d640c6895b7be5c920d309c44b744692063275b3d";
        };
        vma = pkgs.fetchurl {
          url = "https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.4.0.zip";
          sha256 = "ce9a61ea5e72284ac9ccc152c214eef381ab57bfd7383f20232e5a652e3afda6";
        };
        imgui = pkgs.fetchurl {
          url = "https://github.com/ocornut/imgui/archive/refs/tags/v1.92.9b.zip";
          sha256 = "e1c46d676c2bcb7ced847ba27f50553e33a19db97b3cadaec7f8be64449139f8";
        };
        zstd = pkgs.fetchurl {
          url = "https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz";
          sha256 = "eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3";
        };
      };

      # Zig, and Python with lz4 and capstone, for Set up: the files of game-build/scripts/fetch_parts.py (LINUX), under its names. It checks
      # them again and lays them out; a pin that differs from the script's stops the build.
      parts = [
        {
          name = "zig-x86_64-linux-0.17.0.tar.xz";
          url = "https://ziglang.org/download/0.17.0/zig-x86_64-linux-0.17.0.tar.xz";
          sha256 = "1cbe9df9f27e6b78d14ccbca43b6703a404ef79ef1c463de901d7f088d4e2026";
        }
        {
          name = "cpython-3.13.16+20261013-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz";
          url = "https://github.com/astral-sh/python-build-standalone/releases/download/20261013/cpython-3.13.16%2B20261013-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz";
          sha256 = "d0080766b6b74aeb81e1949ef0d9a20e6c17f7b160fb295a69b936ccb17660be";
        }
        {
          name = "capstone-5.0.9-py3-none-manylinux_2_17_x86_64.manylinux2014_x86_64.whl";
          url = "https://files.pythonhosted.org/packages/d1/39/17747862222bb062e86b501f1f148d5ff589b77908b080d30f7f085cbfb7/capstone-5.0.9-py3-none-manylinux_2_17_x86_64.manylinux2014_x86_64.whl";
          sha256 = "273fd8d747d2e35c88f91450be51a603ecfaafb00d96d9f315dcb8689c86193e";
        }
        {
          name = "lz4-4.4.5-cp313-cp313-manylinux2014_x86_64.manylinux_2_17_x86_64.manylinux_2_28_x86_64.whl";
          url = "https://files.pythonhosted.org/packages/d2/fb/ba9256c48266a09012ed1d9b0253b9aa4fe9cdff094f8febf5b26a4aa2a2/lz4-4.4.5-cp313-cp313-manylinux2014_x86_64.manylinux_2_17_x86_64.manylinux_2_28_x86_64.whl";
          sha256 = "451039b609b9a88a934800b5fc6ee401c89ad9c175abf2f4d9f8b2e4ef1afc64";
        }
        {
          name = "python-licenses.rst";
          url = "https://raw.githubusercontent.com/astral-sh/python-build-standalone/20261013/python-licenses.rst";
          sha256 = "e43fb936c6655d7996dba480d7ebdea492d6040ec388eb8ed9d1000f72de8cab";
        }
      ];

      pkpal-parts = pkgs.runCommand "pkpal-parts" { nativeBuildInputs = [ pkgs.python3 ]; } ''
        mkdir cache
        ${lib.concatMapStrings (p: ''
          cp ${pkgs.fetchurl { inherit (p) url sha256; name = lib.strings.sanitizeDerivationName p.name; }} cache/${lib.escapeShellArg p.name}
        '') parts}
        python3 -I ${./game-build/scripts/fetch_parts.py} linux-x64 $out --cache cache
      '';

      pkpal-launcher = pkgs.rustPlatform.buildRustPackage {
        pname = "pkpal-launcher";
        inherit version;
        src = lib.fileset.toSource {
          root = ./.;
          fileset = lib.fileset.unions [
            ./launcher/Cargo.toml
            ./launcher/Cargo.lock
            ./launcher/app
            ./launcher/i18n
            ./launcher/relay
            ./runtime/docs/controls_schema.json
            ./runtime/docs/pkp_ini_schema.json
          ];
        };
        cargoRoot = "launcher";
        buildAndTestSubdir = "launcher";
        cargoLock.lockFile = ./launcher/Cargo.lock;
        cargoBuildFlags = [ "-p" "pkpal" ];
        doCheck = false; # the tests run in .github/workflows/launcher-checks.yml

        nativeBuildInputs = [ pkgs.pkg-config ];
        buildInputs = [ pkgs.udev ];

        meta = with lib; {
          description = "PKPal launcher";
          license = licenses.gpl3Plus;
          platforms = [ "x86_64-linux" ];
        };
      };

      pythonWithPillow = pkgs.python3.withPackages (ps: [ ps.pillow ]);

      pkpal-runtime = pkgs.stdenv.mkDerivation {
        pname = "pkpal-runtime";
        inherit version;
        src = lib.fileset.toSource {
          root = ./.;
          fileset = lib.fileset.unions [
            ./game-build
            ./recomp
            ./runtime
            ./tools/kbm_icons.py
            ./tools/release/licenses
            ./tools/shaders
            ./tools/textures
            ./tools/tiling
            ./CREDITS.md
            ./launcher/scripts/stage-lifter.sh
          ];
        };

        nativeBuildInputs = with pkgs; [
          cmake
          glslang
          ninja
          pkg-config
          pythonWithPillow
          unzip
          wayland-scanner
        ];

        buildInputs = with pkgs; [
          alsa-lib
          dbus
          fribidi
          libdrm
          libgbm
          libGL
          libpulseaudio
          libthai
          libvpx
          libxkbcommon
          pipewire
          udev
          vulkan-headers
          vulkan-loader
          wayland
          wayland-protocols
          libx11
          libxcb
          libxcursor
          libxext
          libxfixes
          libxi
          libxrandr
          libxscrnsaver
          libxtst
        ];

        dontUseCmakeConfigure = true;
        dontUseCmakeBuild = true;
        dontUseCmakeInstall = true;

        configurePhase = ''
          runHook preConfigure

          mkdir -p "$TMPDIR/gfx-deps"
          unpack_dep() {
            local name="$1"
            local archive="$2"
            local stage="$TMPDIR/gfx-deps-stage-$name"
            mkdir -p "$stage"
            case "$archive" in
              *.tar.gz) tar -xzf "$archive" -C "$stage" ;;
              *.zip) unzip -q "$archive" -d "$stage" ;;
            esac
            local top
            top=$(find "$stage" -mindepth 1 -maxdepth 1 -type d | head -n1)
            mv "$top" "$TMPDIR/gfx-deps/$name"
          }

          unpack_dep sdl3 "${gfxDeps.sdl3}"
          unpack_dep vulkan_headers "${gfxDeps.vulkan_headers}"
          unpack_dep volk "${gfxDeps.volk}"
          unpack_dep vma "${gfxDeps.vma}"
          unpack_dep imgui "${gfxDeps.imgui}"
          unpack_dep zstd "${gfxDeps.zstd}"

          cmake -S game-build -B build/rtdll -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DPython3_EXECUTABLE="${pythonWithPillow}/bin/python3" \
            -DFETCHCONTENT_SOURCE_DIR_SDL3="$TMPDIR/gfx-deps/sdl3" \
            -DFETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS="$TMPDIR/gfx-deps/vulkan_headers" \
            -DFETCHCONTENT_SOURCE_DIR_VOLK="$TMPDIR/gfx-deps/volk" \
            -DFETCHCONTENT_SOURCE_DIR_VMA="$TMPDIR/gfx-deps/vma" \
            -DFETCHCONTENT_SOURCE_DIR_IMGUI="$TMPDIR/gfx-deps/imgui" \
            -DFETCHCONTENT_SOURCE_DIR_ZSTD="$TMPDIR/gfx-deps/zstd" \
            -DPKP_RT_DLL=ON \
            -DPKP_RELEASE=ON \
            -DNXRT_UPSCALER_FSR3=ON \
            -DNXRT_LIBVPX_INCLUDE="${pkgs.lib.getDev pkgs.libvpx}/include" \
            -DNXRT_LIBVPX_LIB="${pkgs.lib.getLib pkgs.libvpx}/lib/libvpx.so" \
            -DPKP_VERSION="${version}"

          runHook postConfigure
        '';

        buildPhase = ''
          runHook preBuild
          cmake --build build/rtdll --target pkp_rt -j "$NIX_BUILD_CORES"
          python3 tools/kbm_icons.py --out kbm_icons
          runHook postBuild
        '';

        installPhase = ''
          runHook preInstall

          local share="$out/share/pkpal"
          mkdir -p "$share/tools/build/sdk/kbm_icons" "$share/tools/build/sdk/fonts" \
                   "$share/tools/build/pgo" "$share/tools/shaders" "$share/assets"

          install -m 755 build/rtdll/libpkp_rt.so "$share/libpkp_rt.so"
          install -m 755 build/rtdll/libpkp_rt.so "$share/tools/build/sdk/libpkp_rt.so"

          cp game-build/release_b/pkp_build.py game-build/release_b/pkp_guard.py game-build/release_b/zig_libs.py game-build/release_b/dump_hashes.json "$share/tools/build/"
          cp game-build/release_b/pgo/pkp_pgo.py game-build/release_b/pgo/profile_writer.cpp \
             game-build/release_b/pgo/session.nxs "$share/tools/build/pgo/"

          sh launcher/scripts/stage-lifter.sh "$share/tools/build"

          cp game-build/src/pkp_stub.cpp game-build/src/pkp_rt_api.h "$share/tools/build/sdk/"
          cp kbm_icons/*.png "$share/tools/build/sdk/kbm_icons/"
          cp runtime/assets/fonts/DejaVuSans.ttf "$share/tools/build/sdk/fonts/"
          cp -R runtime/assets/prompts "$share/assets/prompts"
          cp tools/shaders/ampere/extract_corpus.py "$share/tools/shaders/"

          # the licences/ folder, staged like the release packages' one
          # (launcher/scripts/stage-licenses.sh): licence texts, the project's notices and the bundled tools' notices.
          mkdir -p "$share/licenses"
          cp tools/release/licenses/* tools/shaders/licenses/* "$share/licenses/"
          cp runtime/THIRD_PARTY_NOTICES.md "$share/licenses/"
          cp recomp/THIRD_PARTY.md "$share/licenses/THIRD_PARTY_RECOMP.md"
          cp CREDITS.md game-build/release_b/BUNDLED_TOOLS.txt "$share/licenses/"

          runHook postInstall
        '';

        meta = with lib; {
          description = "PKPal native Linux runtime and build kit";
          license = licenses.gpl3Plus;
          platforms = [ "x86_64-linux" ];
        };
      };

      pkpal-harness = pkgs.buildDotnetModule {
        pname = "pkpal-harness";
        inherit version;
        src = lib.fileset.toSource {
          root = ./.;
          fileset = lib.fileset.unions [
            ./tools/shaders
          ];
        };
        projectFile = "tools/shaders/harness/SpirvHarness.csproj";
        dotnet-sdk = pkgs.dotnet-sdk_10;
        dotnet-runtime = pkgs.dotnet-runtime_10;
        selfContainedBuild = true;
        nugetDeps = ./nix/harness-deps.json;
        nativeBuildInputs = [ pkgs.gnupatch ];
        preConfigure = ''
          bash tools/shaders/scripts/setup_ryujinx.sh "${ryubingSrc}"
          chmod -R u+w tools/shaders/third_party/ryubing
          rm -f tools/shaders/third_party/ryubing/nuget.config
        '';

        meta = with lib; {
          description = "PKPal offline Maxwell-to-SPIR-V shader translator";
          license = licenses.gpl3Plus;
          platforms = [ "x86_64-linux" ];
        };
      };

      desktopItem = pkgs.makeDesktopItem {
        name = "io.github.jerbanpls.pkpal";
        desktopName = "PKPal";
        exec = "pkpal";
        icon = "pkpal";
        categories = [ "Game" ];
      };

      pkpal = pkgs.buildFHSEnv {
        name = "pkpal";

        targetPkgs = pkgs: with pkgs; [
          alsa-lib
          dbus
          libdrm
          libGL
          libpulseaudio
          libxkbcommon
          pipewire
          stdenv.cc.cc.lib
          udev
          vulkan-loader
          wayland
          xdg-utils
          libx11
          libxcb
          libxcursor
          libxext
          libxfixes
          libxi
          libxrandr
          libxscrnsaver
          libxtst
          zlib
        ];

        # The launcher looks for its tools, and keeps the game, in the folder it lies in: one in the player's data folder, with the program
        # copied there (a link would lead it back to the store) and links to the rest.
        runScript = pkgs.writeShellScript "pkpal-run" ''
          set -eu
          dir="''${XDG_DATA_HOME:-$HOME/.local/share}/pkpal"
          share="${pkpal-runtime}/share/pkpal"
          link() { mkdir -p "$(dirname "$dir/$2")"; ln -sfn "$1" "$dir/$2"; }

          link "$share/libpkp_rt.so" libpkp_rt.so
          link "$share/assets/prompts" assets/prompts
          link "$share/licenses" licenses
          link "$share/tools/shaders" tools/shaders
          link "$share/tools/build" tools/build
          link "${pkpal-harness}/lib/pkpal-harness" tools/harness
          link "${pkpal-parts}/tools/linux" tools/linux
          cmp -s "${pkpal-launcher}/bin/pkpal" "$dir/PKPal" || install -m 755 "${pkpal-launcher}/bin/pkpal" "$dir/PKPal"
          exec "$dir/PKPal" "$@"
        '';

        extraInstallCommands = ''
          mkdir -p "$out/share/applications" "$out/share/icons/hicolor/256x256/apps"
          cp "${desktopItem}/share/applications/"*.desktop "$out/share/applications/"
          cp "${./launcher/app/assets/icons/leaf-256.png}" "$out/share/icons/hicolor/256x256/apps/pkpal.png"
        '';

        meta = with lib; {
          description = "PKPal launcher and runtime wrapped for NixOS";
          license = licenses.gpl3Plus;
          mainProgram = "pkpal";
          platforms = [ "x86_64-linux" ];
        };
      };

      devLibs = with pkgs; [
        alsa-lib
        dbus
        fribidi
        libdrm
        libgbm
        libGL
        libpulseaudio
        libthai
        libvpx
        libxkbcommon
        pipewire
        udev
        vulkan-loader
        wayland
        libx11
        libxcursor
        libxext
        libxfixes
        libxi
        libxrandr
        libxscrnsaver
        libxtst
        zlib
      ];
    in
    {
      packages.${system} = {
        default = pkpal;
        inherit pkpal pkpal-launcher pkpal-runtime pkpal-harness pkpal-parts;
      };

      apps.${system}.default = {
        type = "app";
        program = "${pkpal}/bin/pkpal";
        meta = pkpal.meta;
      };

      devShells.${system}.default = pkgs.mkShell {
        packages = with pkgs; [
          cargo
          clang
          clippy
          cmake
          dotnet-sdk_10
          gdb
          glslang
          lld
          ninja
          pkg-config
          (python3.withPackages (ps: [ ps.capstone ps.lz4 ps.pillow ]))
          rustc
          rustfmt
          uv
          vulkan-headers
          vulkan-validation-layers
          wayland-protocols
          wayland-scanner
          zig
        ] ++ devLibs;

        shellHook = ''
          export LD_LIBRARY_PATH="${lib.makeLibraryPath devLibs}''${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
        '';
      };
    };
}
