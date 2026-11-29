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

# Patch extracted x86-64 binaries under "prebuilt" (external toolchain) or
# "host" (full output/host directory) on x86_64 hosts whose glibc version is
# not 2.39 using a local glibc 2.39 runtime so prebuilt binaries run without
# upgrading the host OS. Because the prebuilt cross compiler toolchain is built
# on a GitHub x86_64 runner, patching only applies to x86_64 hosts and skips
# other architectures.
function do_patch_glibc
{
    local target_mode="${1:-prebuilt}"
    local target_dir
    local pkg_dir="${HOME}/glibc-2.39-pkg"
    local root_dir="${HOME}/glibc-2.39"
    local glibc_dir="${root_dir}/usr/lib/x86_64-linux-gnu"
    local glibc_ld="${glibc_dir}/ld-linux-x86-64.so.2"
    local deb_name="libc6_2.39-0ubuntu8_amd64.deb"
    local deb_url="http://archive.ubuntu.com/ubuntu/pool/main/g/glibc/${deb_name}"
    local host_glibc_ver

    case "${target_mode}" in
        prebuilt)
            target_dir="${SRC_DIR}/buildroot/output/host/opt/ext-toolchain"
            ;;
        host)
            target_dir="${SRC_DIR}/buildroot/output/host"
            ;;
        *)
            print_error "Unknown do_patch_glibc target mode: ${target_mode}"
            return 1
            ;;
    esac

    host_glibc_ver="$(ldd --version 2> /dev/null | awk 'NR==1 {print $NF}')"

    # Skip unless on an x86_64 host with a glibc version other than 2.39
    if [ "$(uname -m)" != "x86_64" ] || [ -z "${host_glibc_ver}" ] || [ "${host_glibc_ver}" = "2.39" ]; then
        return 0
    fi

    # Fail early if patchelf is missing so unpatched binaries do not fail later
    if ! command -v patchelf > /dev/null 2>&1; then
        print_error "'patchelf' is not installed. Install it to patch the toolchain for glibc 2.39."
        return 1
    fi

    # Ensure target directory exists before patching
    if [ ! -d "${target_dir}" ]; then
        print_error "Target directory not found at ${target_dir}"
        return 1
    fi

    # Download and unpack glibc 2.39 into $HOME without touching system directories
    if [ ! -x "${glibc_ld}" ]; then
        mkdir -p "${pkg_dir}" "${root_dir}"
        if [[ ! -f "${pkg_dir}/${deb_name}" ]]; then
            print_success "Downloading glibc 2.39 package..."
            download_with_progress \
                "${deb_url}" \
                "${pkg_dir}/${deb_name}" || {
                print_error "Failed to download ${deb_name}"
                return 1
            }
        fi
        ASSERT dpkg-deb -x "${pkg_dir}/${deb_name}" "${root_dir}"
    fi

    # Point prebuilt x86-64 ELF binaries to the local glibc 2.39 runtime
    find "${target_dir}" -type f -executable | while read -r bin; do
        if file -b "$bin" | grep -q 'ELF 64-bit LSB .* x86-64'; then
            patchelf --set-interpreter "${glibc_ld}" --set-rpath "${glibc_dir}:\$ORIGIN/../lib" "$bin" 2> /dev/null || true
        fi
    done
}

function do_buildroot
{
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
    ASSERT do_patch_glibc prebuilt
    ASSERT make ${PARALLEL}
    ASSERT do_patch_glibc host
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
    ASSERT make olddefconfig
    ASSERT make ${PARALLEL}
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
