#!/usr/bin/env bash

set -euo pipefail

function verify_deb_sha256
{
    local deb_path="$1"
    local deb_sha256="$2"

    [ -n "${deb_sha256}" ] && [ -f "${deb_path}" ] || return 1
    printf '%s  %s\n' "${deb_sha256}" "${deb_path}" | sha256sum -c --status -
}

function need_glibc_patch
{
    local host_glibc_ver

    host_glibc_ver="$(getconf GNU_LIBC_VERSION 2> /dev/null | awk '$1 == "glibc" {print $2}')"

    # Patch only on x86_64 hosts with a glibc version strictly older than 2.39
    [ "$(uname -m)" = "x86_64" ] \
        && [ -n "${host_glibc_ver}" ] \
        && [ "$(printf '%s\n' "${host_glibc_ver}" 2.39 | sort -V | head -n 1)" != "2.39" ]
}

# SHA-256 for deb_sha256 verified against Ubuntu Noble Packages index via:
# curl -fsSL http://archive.ubuntu.com/ubuntu/dists/noble/main/binary-amd64/Packages.xz \
#   | xz -dc \
#   | awk '
#       $1 == "Package:" { pkg = $2 }
#       $1 == "Version:" { ver = $2 }
#       $1 == "SHA256:" { sha = $2 }
#       $1 == "" {
#         if (!found && pkg == "libc6" && ver == "2.39-0ubuntu8") {
#           print sha
#           found = 1
#         }
#         pkg = ver = sha = ""
#       }
#     '
function patch_glibc
{
    local target_dir="${1:-${SRC_DIR}/buildroot/output/host/opt/ext-toolchain}"
    local pkg_dir="${HOME}/glibc-2.39-pkg"
    local root_dir="${HOME}/glibc-2.39"
    local glibc_dir="${root_dir}/usr/lib/x86_64-linux-gnu"
    local glibc_ld="${glibc_dir}/ld-linux-x86-64.so.2"
    local deb_name="libc6_2.39-0ubuntu8_amd64.deb"
    local deb_sha256="af36c7ac770770fe3d3c10e85d6bc538e76e57570ba7db7d397fb9f654783ef3"
    local deb_url="http://archive.ubuntu.com/ubuntu/pool/main/g/glibc/${deb_name}"
    local deb_path="${pkg_dir}/${deb_name}"
    local deb_part="${deb_path}.part"
    local dyn_elf_re='^ELF 64-bit LSB (shared object|(pie )?executable), x86-64,.*dynamically linked'

    if ! need_glibc_patch; then
        return 0
    fi

    # Fail early if required host tools are missing so unpatched binaries do not fail later
    local tool
    for tool in patchelf dpkg-deb file sha256sum; do
        if ! command -v "${tool}" > /dev/null 2>&1; then
            print_error "'${tool}' is required to patch the toolchain for glibc 2.39."
            return 1
        fi
    done

    # Ensure target directory exists before patching
    if [ ! -d "${target_dir}" ]; then
        print_error "Target directory not found at ${target_dir}"
        return 1
    fi

    # Download and unpack glibc 2.39 into $HOME without touching system directories
    if [ ! -x "${glibc_ld}" ]; then
        mkdir -p "${pkg_dir}" "${root_dir}"

        if [ -f "${deb_path}" ] && ! verify_deb_sha256 "${deb_path}" "${deb_sha256}"; then
            rm -f "${deb_path}"
        fi

        if [ ! -f "${deb_path}" ]; then
            rm -f "${deb_part}"
            print_success "Downloading glibc 2.39 package..."
            if ! download_with_progress "${deb_url}" "${deb_part}"; then
                rm -f "${deb_part}"
                print_error "Failed to download ${deb_name}"
                return 1
            fi
            if ! verify_deb_sha256 "${deb_part}" "${deb_sha256}"; then
                rm -f "${deb_part}"
                print_error "SHA-256 mismatch for ${deb_name}"
                return 1
            fi
            mv -f "${deb_part}" "${deb_path}"
        fi

        ASSERT dpkg-deb -x "${deb_path}" "${root_dir}"
    fi

    # Patch dynamic x86-64 ELF binaries: set interpreter + RPATH when an interpreter
    # exists, or RPATH only for shared libraries without an interpreter.
    while IFS= read -r -d '' bin; do
        local ftype cur_rpath new_rpath
        ftype="$(file -b "${bin}" 2> /dev/null || true)"
        if [[ "${ftype}" =~ ${dyn_elf_re} ]]; then
            chmod u+w "${bin}" 2> /dev/null || true
            cur_rpath="$(patchelf --print-rpath "${bin}" 2> /dev/null || true)"
            if [ -n "${cur_rpath}" ]; then
                new_rpath="${glibc_dir}:${cur_rpath}"
            else
                new_rpath="${glibc_dir}:\$ORIGIN/../lib"
            fi

            if patchelf --print-interpreter "${bin}" > /dev/null 2>&1; then
                if ! patchelf --set-interpreter "${glibc_ld}" --set-rpath "${new_rpath}" "${bin}"; then
                    print_error "patchelf failed on ${bin}"
                    return 1
                fi
            else
                if ! patchelf --set-rpath "${new_rpath}" "${bin}"; then
                    print_error "patchelf failed on ${bin}"
                    return 1
                fi
            fi
        fi
    done < <(find "${target_dir}" \( -type f -executable -o -name '*.so*' \) -print0)
}

if [[ "${BASH_SOURCE[0]}" == "${0}" ]]; then
    : "${SRC_DIR:=/tmp}"
    patch_glibc
fi
