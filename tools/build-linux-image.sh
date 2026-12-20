#!/usr/bin/env bash

# Source common utilities
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${SCRIPT_DIR}/../.ci/common.sh"

function ASSERT
{
    "$@"
    RES=$?
    if [ $RES -ne 0 ]; then
        echo 'Assert failed: "' $* '"'
        exit $RES
    fi
}

PASS_COLOR='\e[32;01m'
NO_COLOR='\e[0m'
function OK
{
    printf " [ ${PASS_COLOR} OK ${NO_COLOR} ]\n"
}

SRC_DIR=/tmp

PARALLEL="-j$(nproc)"

OUTPUT_DIR=./build/linux-image/
mkdir -p $OUTPUT_DIR

# RTC
BR_RTC_PKG_DIR=./tests/system/br_pkgs/rtc

# Doom
BR_DOOM_PKG_DIR=./tests/system/br_pkgs/doom_riscv

# Quake
BR_QUAKE_PKG_DIR=./tests/system/br_pkgs/quake

function create_br_pkg_config()
{
    local pkg_name=$1
    local output_path=$2

    cat << EOF > "${output_path}"
config BR2_PACKAGE_${pkg_name^^}
    bool "${pkg_name}"
    help
        ${pkg_name} package.
EOF
}

function create_br_pkg_makefile()
{
    local pkg_name=$1
    local output_path=$2
    local output_bin_prefix=${3-}
    local makefile_prefix=${4-}
    local artifact=${5-}

    cat << EOF > "${output_path}"
################################################################################
#
# ${pkg_name} package
#
################################################################################

${pkg_name^^}_VERSION = 1.0
${pkg_name^^}_SITE = package/${pkg_name}/src
${pkg_name^^}_SITE_METHOD = local

define ${pkg_name^^}_BUILD_CMDS
EOF

    # Only call cmake if package name is quake
    if [[ "${pkg_name,,}" == *"quake"* ]]; then
        export PATH="${SRC_DIR}/buildroot/output/host/bin:${PATH}"
        cat << EOF >> "${output_path}"
        cd \$(@D)/${makefile_prefix} && cmake -DCMAKE_TOOLCHAIN_FILE=\$(@D)/${makefile_prefix}/port/boards/rv32emu/toolchain.cmake \
                                              -DCROSS_COMPILE=riscv32-buildroot-linux-gnu- \
                                              -DCMAKE_BUILD_TYPE=RELEASE \
                                              -DBOARD_NAME=rv32emu \$(@D)/${makefile_prefix} && cd -
EOF
    fi

    cat << EOF >> "${output_path}"
	\$(MAKE) CROSS="\$(TARGET_CROSS)" CC="\$(TARGET_CC)" LD="\$(TARGET_LD)" -C \$(@D)/${makefile_prefix}
endef

define ${pkg_name^^}_INSTALL_TARGET_CMDS
	\$(INSTALL) -D -m 0755 \$(@D)/${output_bin_prefix}/${pkg_name} \$(TARGET_DIR)/usr/bin
EOF

    if [ -n "${artifact}" ]; then
        cat << EOF >> "${output_path}"
	cp -a \$(@D)/${artifact} \$(TARGET_DIR)/root
EOF
    fi

    cat << EOF >> "${output_path}"
endef

\$(eval \$(generic-package))
EOF
}

function create_br_pkg_src()
{
    local pkg_name=$1
    local src_c_file=$2
    local output_path=$3
    local mk_output_path=$3/Makefile
    local src_output_path=$3/$pkg_name.c

    # Create src directory
    mkdir -p ${output_path}

    # Create makefile
    # the output binary is in lowercase
    cat << EOF > "${mk_output_path}"
all:
	\$(CC) ${pkg_name}.c -o ${pkg_name}
EOF

    # moving C source file
    cp -f ${src_c_file} ${src_output_path}
}

function update_br_pkg_config()
{
    local pkg_name=$1
    local br_pkg_config_file="${SRC_DIR}/buildroot/package/Config.in"
    local source_line="    source \"package/${pkg_name}/Config.in\""

    # Only append if this package's isn't already present in the menu
    if ! grep -q "/${pkg_name}/" "${br_pkg_config_file}"; then
        sed -i '/^menu "Custom packages"/,/^endmenu$/{
            /^endmenu$/i\
'"${source_line}"'
        }' "${br_pkg_config_file}"
    fi
}

function do_patch_doom
{
    local pkg_name="doom"

    mkdir -p ${SRC_DIR}/buildroot/package/${pkg_name}

    # download and unzip Doom artifact(DOOM1.WAD) to buildroot Doom package src
    local artifact_url="https://github.com/sysprog21/rv32emu-prebuilt/blob/655ff89eea0d866c58efa9b6ab1b19dab4aebab7/shareware_doom_iwad.zip?raw=true"
    if [[ ! -f shareware_doom_iwad.zip ]]; then
        print_success "Downloading Doom shareware IWAD..."
        if [ -n "${GH_TOKEN:-}" ]; then
            download_with_headers \
                "${artifact_url}" \
                "Authorization: Bearer ${GH_TOKEN}" \
                > shareware_doom_iwad.zip
        else
            download_with_progress \
                "${artifact_url}" \
                "shareware_doom_iwad.zip"
        fi || {
            print_error "Failed to download Doom IWAD"
            return 1
        }
    fi
    unzip -o -d ${SRC_DIR}/buildroot/package/${pkg_name}/src shareware_doom_iwad.zip

    create_br_pkg_config ${pkg_name} ${SRC_DIR}/buildroot/package/${pkg_name}/Config.in
    create_br_pkg_makefile ${pkg_name} ${SRC_DIR}/buildroot/package/${pkg_name}/${pkg_name}.mk "riscv" "riscv" "DOOM1.WAD"
    # cp Doom submodule's src to buildroot Doom package src
    mkdir -p ${SRC_DIR}/buildroot/package/${pkg_name}/src
    cp -rf ${BR_DOOM_PKG_DIR}/src ${SRC_DIR}/buildroot/package/${pkg_name}/

    # Need to sed -i --specs=nano.spec to avoid nanolibc and -Bstatic to avoid static linking
    sed -i 's/--specs=nano\.specs//g' ${SRC_DIR}/buildroot/package/${pkg_name}/src/riscv/Makefile
    sed -i 's/-Bstatic,//g' ${SRC_DIR}/buildroot/package/${pkg_name}/src/riscv/Makefile
    # rename output binary from doom-riscv.elf to doom
    sed -i 's/doom-riscv\.elf/doom/g' ${SRC_DIR}/buildroot/package/${pkg_name}/src/riscv/Makefile

    update_br_pkg_config ${pkg_name}
}

function do_patch_quake
{
    local pkg_name="quake"

    mkdir -p ${SRC_DIR}/buildroot/package/${pkg_name}

    # download and unzip Quake artifact(id1/pak0.pak) to buildroot Quake package src
    local artifact_url="https://www.libsdl.org/projects/quake/data/quakesw-1.0.6.zip"
    if [[ ! -f quakesw-1.0.6.zip ]]; then
        print_success "Downloading Quake shareware data..."
        if [ -n "${GH_TOKEN:-}" ]; then
            download_with_headers \
                "${artifact_url}" \
                "Authorization: Bearer ${GH_TOKEN}" \
                > quakesw-1.0.6.zip
        else
            download_with_progress \
                "${artifact_url}" \
                "quakesw-1.0.6.zip"
        fi || {
            print_error "Failed to download Quake data"
            return 1
        }
    fi
    unzip -o -d ${SRC_DIR}/buildroot/package/${pkg_name}/src quakesw-1.0.6.zip

    create_br_pkg_config ${pkg_name} ${SRC_DIR}/buildroot/package/${pkg_name}/Config.in
    create_br_pkg_makefile ${pkg_name} ${SRC_DIR}/buildroot/package/${pkg_name}/${pkg_name}.mk "port/boards/rv32emu" "" "id1/"

    # cp Quake submodule's src to buildroot Quake package src
    mkdir -p ${SRC_DIR}/buildroot/package/${pkg_name}/src
    cp -rf ${BR_QUAKE_PKG_DIR}/* ${SRC_DIR}/buildroot/package/${pkg_name}/src

    update_br_pkg_config ${pkg_name}
}

# This function patches the packages when building the rootfs.cpio from scratch
function do_patch_buildroot
{
    local br_pkg_config_file="${SRC_DIR}/buildroot/package/Config.in"

    # Only append if the custom packages menu block isn't already present in the menu
    if ! grep -q "Custom packages" "${br_pkg_config_file}"; then
        cat << EOF >> "${br_pkg_config_file}"
menu "Custom packages"
endmenu
EOF
    fi

    # RTC self-contained C files
    for c in $(find ${BR_RTC_PKG_DIR} -type f); do
        local basename="$(basename ${c})"
        local pkg_name="${basename%.*}"

        mkdir -p ${SRC_DIR}/buildroot/package/${pkg_name}

        create_br_pkg_config ${pkg_name} ${SRC_DIR}/buildroot/package/${pkg_name}/Config.in
        create_br_pkg_makefile ${pkg_name} ${SRC_DIR}/buildroot/package/${pkg_name}/${pkg_name}.mk
        create_br_pkg_src ${pkg_name} ${c} ${SRC_DIR}/buildroot/package/${pkg_name}/src

        update_br_pkg_config ${pkg_name}
    done

    do_patch_doom

    do_patch_quake

    do_patch_fix_rpath
}

# Buildroot's host-finalize runs 'fix-rpath host' on every make without passing
# TOOLCHAIN_EXTERNAL_DOWNLOAD_INSTALL_DIR, so fix-rpath does not skip the
# external toolchain as intended. It then drops the glibc RPATH added by
# patch_glibc because that path is outside HOST_DIR, which breaks the toolchain
# on older-glibc hosts. Pass the variable so the toolchain is skipped.
function do_patch_fix_rpath
{
    local br_makefile="${SRC_DIR}/buildroot/Makefile"
    local var='TOOLCHAIN_EXTERNAL_DOWNLOAD_INSTALL_DIR'

    grep -qF "${var}=\$(${var})" "${br_makefile}" && return 0
    sed -i "s|^\([[:space:]]*\)\(\$(TOPDIR)/support/scripts/fix-rpath host\)$|\1${var}=\$(${var}) \\\\\n\1\2|" "${br_makefile}"
    if ! grep -qF "${var}=\$(${var})" "${br_makefile}"; then
        print_error "Failed to patch the fix-rpath host invocation in ${br_makefile}"
        exit 1
    fi
}

# Use custom prebuilt external toolchain if BUILDROOT_TOOLCHAIN_URL is set,
# otherwise the latest one prebuilt at rv32emu-prebuilt
#
# Buildroot does not switch toolchains in an existing build;
# run "make clean" in /tmp/buildroot and remove /tmp/buildroot/dl/toolchain-external-custom/riscv32-buildroot-linux-gnu_sdk-buildroot.tar.gz
# before using a different one.
function do_toolchain_url
{
    if [ -z "${BUILDROOT_TOOLCHAIN_URL:-}" ]; then
        local tag
        tag=$(fetch_latest_release Buildroot-Toolchain) || exit 1
        BUILDROOT_TOOLCHAIN_URL="https://github.com/sysprog21/rv32emu-prebuilt/releases/download/${tag}/riscv32-buildroot-linux-gnu_sdk-buildroot.tar.gz"
    fi
    echo "BR2_TOOLCHAIN_EXTERNAL_URL=\"${BUILDROOT_TOOLCHAIN_URL}\"" >> ${SRC_DIR}/buildroot/.config
}

function do_buildroot
{
    local toolchain_dir="${SRC_DIR}/buildroot/output/host/opt/ext-toolchain"

    source "${SCRIPT_DIR}/patch_glibc.sh" || exit 1

    cp -f assets/system/configs/buildroot.config ${SRC_DIR}/buildroot/.config
    do_toolchain_url
    cp -f assets/system/configs/busybox.config ${SRC_DIR}/buildroot/busybox.config
    # Otherwise, the error below raises:
    #   You seem to have the current working directory in your
    #   LD_LIBRARY_PATH environment variable. This doesn't work.
    unset LD_LIBRARY_PATH
    do_patch_buildroot
    pushd ${SRC_DIR}/buildroot
    ASSERT make olddefconfig
    ASSERT make toolchain-external-custom-extract

    # Patch the extracted toolchain before anything is compiled with it. If a
    # manual clean under ${SRC_DIR}/buildroot re-extracts it, re-run this
    # script to patch it again.
    ASSERT patch_glibc "${toolchain_dir}"
    ASSERT make ${PARALLEL}
    popd
    ASSERT cp -f ${SRC_DIR}/buildroot/output/images/rootfs.cpio ${OUTPUT_DIR}
    ASSERT cp -f ${SRC_DIR}/buildroot/output/images/rootfs.cpio.gz ${OUTPUT_DIR}

    # Buildroot backward compatibility, rename ext2 to ext4 for clear
    ASSERT cp -f ${SRC_DIR}/buildroot/output/images/rootfs.ext2 ${OUTPUT_DIR}/rootfs.ext4
    ASSERT cp -f ${SRC_DIR}/buildroot/output/images/rootfs.ext2.gz ${OUTPUT_DIR}/rootfs.ext4.gz
}

function do_linux
{
    cp -f assets/system/configs/linux.config ${SRC_DIR}/linux/.config
    export PATH="${SRC_DIR}/buildroot/output/host/bin:${SRC_DIR}/buildroot/output/host/sbin:${PATH}"
    export CROSS_COMPILE=riscv32-buildroot-linux-gnu-
    export ARCH=riscv
    pushd ${SRC_DIR}/linux
    # Read by mk/external.mk, which must know what the objects were built from.
    echo unfinished > .built-version
    ASSERT make olddefconfig
    ASSERT make ${PARALLEL}
    make -s kernelversion > .built-version
    popd
    ASSERT cp -f ${SRC_DIR}/linux/arch/riscv/boot/Image ${OUTPUT_DIR}
    ASSERT cp -f ${SRC_DIR}/linux/arch/riscv/boot/Image.gz ${OUTPUT_DIR}
    ASSERT debugfs -w -R "write ${OUTPUT_DIR}/Image Image" ${OUTPUT_DIR}/rootfs.ext4
    ASSERT cmp ${OUTPUT_DIR}/Image <(debugfs -R "cat /Image" ${OUTPUT_DIR}/rootfs.ext4 2> /dev/null)
    ASSERT gzip -n -9 -f -k ${OUTPUT_DIR}/rootfs.ext4
}

function do_simplefs
{
    pushd $SRC_DIR/simplefs
    ASSERT make KDIR=$SRC_DIR/linux $PARALLEL
    popd
    ASSERT cp -f $SRC_DIR/simplefs/simplefs.ko $OUTPUT_DIR
}

function do_uboot
{
    cp -f assets/system/configs/u-boot.config ${SRC_DIR}/u-boot/.config
    export PATH="${SRC_DIR}/buildroot/output/host/bin:${PATH}"
    export CROSS_COMPILE=riscv32-buildroot-linux-gnu-
    pushd ${SRC_DIR}/u-boot
    ASSERT make olddefconfig
    ASSERT make ${PARALLEL} u-boot.bin
    popd
    ASSERT cp -f ${SRC_DIR}/u-boot/u-boot.bin ${OUTPUT_DIR}
}

do_buildroot && OK
do_linux && OK
do_simplefs && OK
do_uboot && OK
