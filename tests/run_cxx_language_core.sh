#!/bin/sh
set -eu

out=${1:?expected build output directory}
exception_runtime_i686=${2:?expected i686 exception runtime object}
exception_runtime_x64=${3:?expected x86-64 exception runtime object}

# build_and_run ARCH START NAME [EXTRA_C_SOURCES]
# EXTRA_C_SOURCES are compiled freestanding for the same architecture and
# linked with the program (used by the operator new tests for the libc++
# allocation runtime and its host hooks).
build_and_run() {
    arch=$1
    start=$2
    name=$3
    extra=${4:-}
    extra_objects=""
    for source in $extra; do
        base=$(basename "$source" .c)
        if [ "$arch" = x86 ]; then
            object="$out/$name-$base-$arch.o"
            gcc -m32 -c -ffreestanding -fno-builtin -fno-stack-protector \
                -fno-pic -fno-pie -I../../RinOS-SDK/include \
                -I../../libs/libcxx -o "$object" "$source"
        else
            object="$out/$name-$base-$arch.o"
            gcc -c -ffreestanding -fno-builtin -fno-stack-protector \
                -fno-pic -fno-pie -I../../RinOS-SDK/include \
                -I../../libs/libcxx -o "$object" "$source"
        fi
        extra_objects="$extra_objects $object"
    done
    if [ "$arch" = x86 ]; then
        gcc -m32 -c -o "$out/$name-$arch.o" "$out/$name-$arch.s"
        gcc -m32 -c -o "$out/$name-start-$arch.o" "$start"
        gcc -m32 -nostdlib -static -no-pie -Wl,--entry=_start \
            -o "$out/$name-$arch" \
            "$out/$name-start-$arch.o" "$out/$name-$arch.o" $extra_objects \
            "$exception_runtime_i686"
    else
        gcc -c -o "$out/$name-$arch.o" "$out/$name-$arch.s"
        gcc -c -o "$out/$name-start-$arch.o" "$start"
        gcc -nostdlib -static -no-pie -Wl,--entry=_start \
            -o "$out/$name-$arch" \
            "$out/$name-start-$arch.o" "$out/$name-$arch.o" $extra_objects \
            "$exception_runtime_x64"
    fi
    "$out/$name-$arch"
}

new_delete_runtime="../../libs/libcxx/new_runtime.c tests/cxx_new_delete_runtime_hooks.c"

build_and_run x86 tests/cxx_new_delete_i686_start.s new-delete "$new_delete_runtime"
build_and_run x64 tests/cxx_new_delete_x64_start.s new-delete "$new_delete_runtime"
build_and_run x86 tests/cxx_member_methods_i686_start.s adl
build_and_run x64 tests/cxx_member_methods_x64_start.s adl
build_and_run x86 tests/cxx_member_methods_i686_start.s virtual-dispatch
build_and_run x64 tests/cxx_member_methods_x64_start.s virtual-dispatch
build_and_run x86 tests/cxx_member_methods_i686_start.s field-initializers
build_and_run x64 tests/cxx_member_methods_x64_start.s field-initializers
build_and_run x86 tests/cxx_member_methods_i686_start.s inheritance
build_and_run x64 tests/cxx_member_methods_x64_start.s inheritance
