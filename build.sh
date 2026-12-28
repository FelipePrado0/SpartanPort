#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
mkdir -p out
# Windows: MSYS2 CLANG64 (packages in packaging/windows/README.md). The GPU library is static
# there and CMake links spartanport-probe.exe as well. PGO and LTO are off by default:
# SPARTAN_PGO=generate writes pgo/ while the game runs, SPARTAN_PGO=use SPARTAN_LTO=ON builds with it.
case $(uname -s) in
MINGW*|MSYS*)
    # shellcheck source=msys2-env.sh
    source ./msys2-env.sh
    for tool in clang cmake ninja pkg-config; do
        command -v "$tool" >/dev/null || { echo "Need $tool from MSYS2 CLANG64 (packaging/windows/README.md)." >&2; exit 1; }
    done
    if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ||
          ! -f gpu/third_party/xbyak/xbyak/xbyak.h ]]; then
        git submodule update --init --recursive
    fi
    # --ignore-whitespace: a clone made by Git for Windows checks the submodule out with CRLF, and
    # the LF patches would neither match nor be seen as applied.
    for patch in gpu/patches/fsr-vulkan/*.patch; do
        if ! git -C gpu/third_party/fsr-vulkan apply --ignore-whitespace --reverse --check "$PWD/$patch" 2>/dev/null; then
            git -C gpu/third_party/fsr-vulkan apply --ignore-whitespace "$PWD/$patch"
        fi
    done
    mkdir -p pgo
    if [[ ${SPARTAN_PGO:-off} == use ]] && compgen -G 'pgo/*.profraw' >/dev/null; then
        llvm-profdata merge -o pgo/spartanport.profdata pgo/*.profraw
    elif [[ ${SPARTAN_PGO:-off} == use && ! -f pgo/spartanport.profdata ]]; then
        cp packaging/windows/spartanport.profdata pgo/ # the recorded one that released builds use
    fi
    cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DSPARTAN_PGO="${SPARTAN_PGO:-off}" -DSPARTAN_PGO_DIR="$(cygpath -m "$PWD/pgo")" \
        -DSPARTAN_LTO="${SPARTAN_LTO:-OFF}" -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ >/dev/null
    echo "GPU library and loader: LTO ${SPARTAN_LTO:-OFF}"
    if ! ninja -C out/gpu spartanport-probe spartanport-gpu-capabilities spartanport-play > out/gpu-build.log 2>&1; then
        grep -v '^\[' out/gpu-build.log | tail -40 >&2
        echo 'Build failed (full log: out/gpu-build.log)' >&2; exit 1
    fi
    cp out/gpu/spartanport-probe.exe out/gpu/spartanport-gpu-capabilities.exe out/gpu/spartanport-play.exe out/
    # The game reads the shipped shader list from shaders/ beside its executable, as packaged.
    mkdir -p out/shaders && cp shaders/*.spm out/shaders/
    echo "Built $PWD/out/spartanport-probe.exe"
    if [[ ${1:-} == --test ]]; then
        for test in services savedata; do
            clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc "tests/test_$test.c" tests/windows_no_dialogs.c src/compat_win.c -lbcrypt -o "out/$test-test.exe"
            "out/$test-test.exe"
        done
        ninja -C out/gpu reg-dirty-test frame-pacing-test graphics-settings-test hud-rule-test health-test health-hook-test player-hook-test ledge-hook-test cloth-hook-test draw-block-hook-test slot-vector-test subresource-extent-test irq-controller-test stage-profile-test vertex-table-test native-mesh-test record-stream-test vertex-layout-test draw-pipe-copies-test spin-lock-test image-up-to-date-test seats-test cpu-sampler-test readback-bounds-test png-decode-test save-list-test overlay-layout-test menu-confirm-swap-test
        out/gpu/reg-dirty-test.exe
        out/gpu/frame-pacing-test.exe
        out/gpu/graphics-settings-test.exe
        out/gpu/hud-rule-test.exe
        out/gpu/health-test.exe
        out/gpu/health-hook-test.exe
        out/gpu/player-hook-test.exe
        out/gpu/ledge-hook-test.exe
        out/gpu/cloth-hook-test.exe
        out/gpu/draw-block-hook-test.exe
        out/gpu/slot-vector-test.exe
        out/gpu/subresource-extent-test.exe
        out/gpu/irq-controller-test.exe
        out/gpu/stage-profile-test.exe
        out/gpu/vertex-table-test.exe
        out/gpu/native-mesh-test.exe
        out/gpu/record-stream-test.exe
        out/gpu/vertex-layout-test.exe
        out/gpu/draw-pipe-copies-test.exe
        out/gpu/spin-lock-test.exe
        out/gpu/image-up-to-date-test.exe
        out/gpu/seats-test.exe
        out/gpu/cpu-sampler-test.exe
        out/gpu/readback-bounds-test.exe
        out/gpu/png-decode-test.exe
        out/gpu/save-list-test.exe
        out/gpu/overlay-layout-test.exe
        out/gpu/menu-confirm-swap-test.exe
    fi
    exit 0
    ;;
esac
if [[ -z ${CC:-} ]]; then
    CC=$(command -v cc || command -v gcc || true)
    if [[ -z $CC ]]; then
        for candidate in /nix/store/*-gcc-wrapper-*/bin/gcc; do
            if [[ -x $candidate ]]; then CC=$candidate; break; fi
        done
    fi
fi
if [[ -z ${CC:-} ]]; then echo 'Install GCC/Clang or set CC.' >&2; exit 1; fi
# Dependencies come from pkg-config (Vulkan loader/headers, SDL3). On NixOS the
# environment is provided by shell.nix; re-enter it automatically if needed.
if ! { command -v pkg-config >/dev/null && pkg-config --exists vulkan sdl3 && command -v cmake >/dev/null && command -v ninja >/dev/null; }; then
    if [[ -z ${SPARTAN_IN_NIX_SHELL:-} ]] && command -v nix-shell >/dev/null; then
        exec env SPARTAN_IN_NIX_SHELL=1 nix-shell shell.nix --run "bash build.sh $*"
    fi
    echo 'Need pkg-config with vulkan and sdl3, cmake and ninja (see shell.nix).' >&2; exit 1
fi
read -r -a includes <<< "$(pkg-config --cflags vulkan sdl3 libavcodec libavutil libswscale)"
read -r -a libraries <<< "$(pkg-config --libs vulkan sdl3 libavcodec libavutil libswscale)"
# GPU library (shadPS4 video core + drivers), built by CMake into out/gpu/libspartanportgpu.so.
# SPARTAN_PGO: generate (instrumented build that writes pgo/ while the game runs), use, off.
# Default: use the profile in pgo/ when there is one. SPARTAN_LTO=OFF disables link-time optimization.
pgo=${SPARTAN_PGO:-}
if [[ -z $pgo ]]; then
    if [[ -n $(find pgo -name '*.gcda' -print -quit 2>/dev/null) ]]; then pgo=use; else pgo=off; fi
fi
mkdir -p pgo
# Submodules (git clone --recursive, or: git submodule update --init) and this port's changes
# to FSR-Vulkan (gpu/patches/fsr-vulkan), applied to its working tree once.
if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ]]; then
    git submodule update --init --recursive
fi
for patch in gpu/patches/fsr-vulkan/*.patch; do
    if ! git -C gpu/third_party/fsr-vulkan apply --ignore-whitespace --reverse --check "$PWD/$patch" 2>/dev/null; then
        git -C gpu/third_party/fsr-vulkan apply --ignore-whitespace "$PWD/$patch"
    fi
done
cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DSPARTAN_PGO="$pgo" \
    -DSPARTAN_LTO="${SPARTAN_LTO:-ON}" -DSPARTAN_PGO_DIR="$PWD/pgo" >/dev/null
echo "GPU library: PGO $pgo, LTO ${SPARTAN_LTO:-ON}"
# A failed GPU build must stop here: an older libspartanportgpu.so would otherwise be used silently.
if ! ninja -C out/gpu spartanportgpu > out/gpu-build.log 2>&1; then
    grep -v '^\[' out/gpu-build.log | tail -40 >&2
    echo 'GPU library build failed (full log: out/gpu-build.log)' >&2; exit 1
fi
# $ORIGIN/gpu: packaged copies keep the library next to the binary without patching it.
gpu=(-Lout/gpu -lspartanportgpu -Wl,-rpath,'$ORIGIN/gpu' -Wl,-rpath,"$PWD/out/gpu" -rdynamic)
runtime=(src/runtime*.c)
# Third-party decoders: compiled once, without this project's -Werror policy.
atrac9=(third_party/LibAtrac9/C/src/*.c)
if [[ ! -f out/libatrac9.a || -n $(find third_party/LibAtrac9/C/src -newer out/libatrac9.a -name '*.c') ]]; then
    rm -rf out/atrac9 && mkdir -p out/atrac9
    for source in "${atrac9[@]}"; do "$CC" -std=c99 -O2 -g -w -c "$source" -o "out/atrac9/$(basename "${source%.c}").o"; done
    ar rcs out/libatrac9.a out/atrac9/*.o
fi
# isa_emulate runs inside guest code: no XMM/YMM.
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -mgeneral-regs-only -c src/isa_emulate.c -o out/isa_emulate.o
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -no-pie "${includes[@]}" -I. -Isrc src/probe.c "${runtime[@]}" src/cpu_check.c src/vulkan_smoke.c out/isa_emulate.o src/isa_rewrite.c out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/spartanport-probe
# The game reads the shipped shader list from shaders/ beside its executable, as packaged.
mkdir -p out/shaders && cp shaders/*.spm out/shaders/
echo "Built $PWD/out/spartanport-probe"
# GPU check for run.sh (live_resolution=auto): links only the Vulkan loader.
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -Igpu/shadps4 tools/gpu_capabilities.c "${libraries[@]}" -o out/spartanport-gpu-capabilities
if [[ ${1:-} == --test ]]; then
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_pad.c "${libraries[@]}" -lm -o out/pad-test
    out/pad-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_runtime.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/runtime-test
    out/runtime-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_memory.c -o out/memory-test
    out/memory-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_low_handles.c src/runtime_memory.c src/runtime_mutex.c -o out/low-handles-test
    out/low-handles-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_memory_read_backing.c -o out/memory-read-backing-test
    out/memory-read-backing-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_audio.c "${libraries[@]}" -o out/audio-test
    out/audio-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_file_mods.c -o out/file-mods-test
    out/file-mods-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_sema.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/sema-test
    out/sema-test
    "$CC" -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror -I. -Isrc tests/test_content.c src/runtime_content.c -o out/content-test
    out/content-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_new_game.c src/runtime_new_game.c -o out/new-game-test
    out/new-game-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_mp3.c src/runtime_mp3.c out/libatrac9.a -lm "${libraries[@]}" -o out/mp3-test
    out/mp3-test tests/data/sine.mp3
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_videodec.c "${libraries[@]}" -o out/videodec-test
    out/videodec-test tests/data/tiny.h264
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_services.c -o out/services-test
    out/services-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_savedata.c -o out/savedata-test
    out/savedata-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -mbmi -mlzcnt -mmovbe -I. -Isrc tests/test_isa_emulate.c out/isa_emulate.o -o out/isa-emulate-test
    out/isa-emulate-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -c src/isa_rewrite.c -I. -Isrc -o out/isa_rewrite.o
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -mbmi -mlzcnt -I. -Isrc tests/test_isa_stub.c out/isa_rewrite.o out/isa_emulate.o -o out/isa-stub-test
    out/isa-stub-test tests/data/isa_fixture.bin
    ninja -C out/gpu reg-dirty-test frame-pacing-test graphics-settings-test hud-rule-test health-test health-hook-test slot-vector-test subresource-extent-test irq-controller-test stage-profile-test vertex-table-test native-mesh-test record-stream-test vertex-layout-test draw-pipe-copies-test spin-lock-test image-up-to-date-test seats-test cpu-sampler-test readback-bounds-test png-decode-test save-list-test overlay-layout-test menu-confirm-swap-test
    out/gpu/reg-dirty-test
    out/gpu/frame-pacing-test
    out/gpu/graphics-settings-test
    out/gpu/hud-rule-test
    out/gpu/health-test
    out/gpu/health-hook-test
    out/gpu/slot-vector-test
    out/gpu/subresource-extent-test
    out/gpu/irq-controller-test
    out/gpu/stage-profile-test
    out/gpu/vertex-table-test
    out/gpu/native-mesh-test
    out/gpu/record-stream-test
    out/gpu/vertex-layout-test
    out/gpu/draw-pipe-copies-test
    out/gpu/spin-lock-test
    out/gpu/image-up-to-date-test
    out/gpu/seats-test
    out/gpu/cpu-sampler-test
    out/gpu/readback-bounds-test
    out/gpu/png-decode-test
    out/gpu/save-list-test
    out/gpu/overlay-layout-test
    out/gpu/menu-confirm-swap-test
fi
