Licences and notices of PKPal
=============================

PKPal is free software under the GNU General Public License, version 3 or later (LICENSE.txt in the folder above this one).
This folder holds the licence text of every other component a release package contains, one file per component, named
LICENSE.<component>.<licence>.txt, and the notices that go with them. Each text was taken from the upstream project at the version
the release is built from.

Notices
  THIRD_PARTY_NOTICES.md      what the runtime (pkp_rt) takes from which project, and under which licence
  THIRD_PARTY_RECOMP.md       the same for the lifter in tools/build/recomp
  THIRD_PARTY_CRATES.txt      the Rust crates the launcher is built from, with the licence text of each
  CREDITS.md                  the projects PKPal builds on
  BUNDLED_TOOLS.txt           the build tools and unchanged libraries that come in the packages

Components of the runtime (pkp_rt, libpkp_rt) and the game layer
  SDL3 (zlib), Dear ImGui (MIT), volk (MIT), VulkanMemoryAllocator (MIT), Vulkan-Headers (Apache-2.0 OR MIT), zstd (BSD-3-Clause),
  miniz (MIT), SMAA (MIT), NVIDIA Image Scaling (MIT), AMD FidelityFX FSR 1 and FidelityFX API headers (MIT),
  NVIDIA Streamline headers (MIT), the NVN header (MIT), libvpx and its x86inc macros (BSD-3-Clause, ISC; x86inc in the x64 builds),
  astc-encoder (Apache-2.0), bc7enc_rdo (MIT or public domain, bc7e under Apache-2.0), ISPC (BSD-3-Clause), DejaVu fonts
  (Bitstream Vera licence), Font Awesome Free icons (CC BY 4.0: the icons of the in-game Settings tabs), Tabler Icons (MIT: the
  icons of the touch controls), Qualcomm Snapdragon Game Super Resolution 1 and 2 (BSD-3-Clause), bcdec (MIT or public domain).
Frame generation library of the Android app (libbloodframe.so)
  Bloodframe and lsfg-vk (MIT), dxbc from DXVK (zlib/libpng), pe-parse (MIT), volk (MIT). The Lossless Scaling models it runs are
  not part of any package: they are read from the player's own copy of that program.
Code adapted from other projects
  pokopia-native and its co-op module pokopia-coop (MIT), the coop-anything co-op flight recorder (MIT), SuperMarioWonderRecomp (MIT),
  Ryujinx / ryubing (MIT), totk-pc-recomp (MIT), musl (MIT), libnx (ISC), LLVM libc++abi (Apache-2.0 with LLVM exception), yuzu and Eden (GPL-2.0-or-later), smo-recomp (GPL-3.0),
  Mesa NAK (MIT).
Shader translator (spirv_harness): Ryujinx's shader translator (MIT, LICENSE.Ryubing.MIT) and the .NET runtime (MIT, with
  NOTICE.dotnet-runtime-third-party.txt).
Logo: the name is set in Fredoka (OFL 1.1).
Shader tools: Sascha Willems' Vulkan samples (MIT, the stand-in shader corpus).
Launcher: a part of Noto Sans CJK (OFL 1.1, LICENSE.NotoSansCJK.OFL-1.1.txt), and the crates in THIRD_PARTY_CRATES.txt, with the fonts egui
  brings.
Texts kept from earlier builds, for parts no package holds now: Inter, Lucide, @tauri-apps/api, PokoHex, BCnEncoder.Net and the
  AppImage libraries.
Optimized build (Windows x64 and Linux x64 packages, tools/build/pgo/tools): LLVM's llvm-profdata and profile runtime
  (Apache-2.0 with LLVM exception, LICENSE.LLVM.Apache-2.0-LLVM-exception.txt).
Windows package: libusb (LGPL-2.1-or-later; the unchanged official libusb-1.0.dll). The packages' bundled build tools (Zig, Python,
  FSR 3 and Streamline libraries) are described in BUNDLED_TOOLS.txt, which names the licence text of each.

Source code of GPL and LGPL components
  PKPal: the release tag in https://github.com/jerbanpls/pkpal, which holds every file this package is built from, including the
    launcher, the runtime, the lifter and the scripts that make this package.
  The source archives below are among the files of this version's release page, https://github.com/jerbanpls/pkpal/releases.
  libusb: libusb-1.0.30.tar.bz2, the source of the libusb 1.0.30 release this package's
    libusb-1.0.dll is built from. The DLL is loaded by name at run time, so any compatible build of libusb-1.0.dll can replace it.
