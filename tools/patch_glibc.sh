# shellcheck shell=bash
# Sourced by tools/build-linux-image.sh, not executed: no shebang on purpose.
# Relies on print_error, print_success and download_with_progress from
# .ci/common.sh.

function verify_deb_sha256
{
    local deb_path="$1"
    local deb_sha256="$2"

    [ -n "${deb_sha256}" ] && [ -f "${deb_path}" ] || return 1
    printf '%s  %s\n' "${deb_sha256}" "${deb_path}" | sha256sum -c --status -
}

# Return success if version $1 <= version $2
function version_le
{
    [ "$(printf '%s\n' "$1" "$2" | sort -V | head -n 1)" = "$1" ]
}

# Fill array $2 with dynamically linked x86-64 ELF files under $1, skipping
# foreign-architecture files such as the RISC-V sysroot. Fail if the directory
# cannot be fully enumerated, so a failed scan is not mistaken for an empty one.
function find_host_elfs
{
    local -n elfs="$2"
    local dyn_elf_re='^ELF 64-bit LSB (shared object|(pie )?executable), x86-64,.*dynamically linked'
    local list bin ftype rc=0

    elfs=()
    list="$(mktemp)" || return 1
    # Collect into a file first: find's exit status is lost in a process substitution
    find "$1" \( -type f -executable -o -name '*.so*' \) -print0 > "${list}" || rc=1
    if [ "${rc}" -eq 0 ]; then
        while IFS= read -r -d '' bin; do
            if ! ftype="$(file -b "${bin}")"; then
                rc=1
                break
            fi
            if [[ "${ftype}" =~ ${dyn_elf_re} ]]; then
                elfs+=("${bin}")
            fi
        done < "${list}"
    fi
    rm -f "${list}"
    return "${rc}"
}

# Print the highest GLIBC_x.y symbol version required by the given ELF files,
# or nothing if none is required.
function get_required_glibc_ver
{
    local vers

    vers="$(readelf -V --wide "$@")" || return 1
    grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' <<< "${vers}" \
        | sed 's/^GLIBC_//' \
        | sort -uV \
        | tail -n 1
}

# Print "<version> <deb name> <deb URL> <SHA-256>" of the oldest known Ubuntu
# libc6 package that provides glibc version $1 or newer. Pin the release-pocket
# builds of LTS releases: superseded -updates builds are removed from the pool.
# SHA-256 values come from dists/<release>/main/binary-amd64/Packages.xz.
function resolve_glibc_pkg
{
    local pool="http://archive.ubuntu.com/ubuntu/pool/main/g/glibc"
    local ver deb sha

    while read -r ver deb sha; do
        if version_le "$1" "${ver}"; then
            printf '%s %s %s %s\n' "${ver}" "${deb}" "${pool}/${deb}" "${sha}"
            return 0
        fi
    done << 'EOF'
2.39 libc6_2.39-0ubuntu8_amd64.deb af36c7ac770770fe3d3c10e85d6bc538e76e57570ba7db7d397fb9f654783ef3
2.43 libc6_2.43-2ubuntu2_amd64.deb c13775dc0c984403f3fcad229d14507a9f387763bd07ace1e5f93897ee6b8434
EOF
    return 1
}

function patch_glibc
{
    local target_dir="${1:-${SRC_DIR}/buildroot/output/host/opt/ext-toolchain}"
    local build_dir
    build_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/build"

    # Ensure target directory exists before patching
    if [ ! -d "${target_dir}" ]; then
        print_error "Target directory not found at ${target_dir}"
        return 1
    fi

    # The prebuilt toolchain only runs on x86_64 glibc hosts
    local host_glibc_ver
    [ "$(uname -m)" = "x86_64" ] || return 0
    host_glibc_ver="$(getconf GNU_LIBC_VERSION 2> /dev/null | awk '$1 == "glibc" {print $2}')"
    [ -n "${host_glibc_ver}" ] || return 0

    # Scan the toolchain once and reuse the list for the version probe and patching
    local -a host_elfs
    if ! find_host_elfs "${target_dir}" host_elfs; then
        print_error "Failed to scan ${target_dir} for host ELF files"
        return 1
    fi
    [ "${#host_elfs[@]}" -gt 0 ] || return 0

    local req_glibc_ver
    if ! req_glibc_ver="$(get_required_glibc_ver "${host_elfs[@]}")"; then
        print_error "Failed to read glibc version requirements under ${target_dir}"
        return 1
    fi

    # Patch only when the host glibc is strictly older than the required version
    if [ -z "${req_glibc_ver}" ] || version_le "${req_glibc_ver}" "${host_glibc_ver}"; then
        return 0
    fi

    # Fail early if required host tools are missing so unpatched binaries do not fail later
    local tool
    for tool in patchelf dpkg-deb sha256sum; do
        if ! command -v "${tool}" > /dev/null 2>&1; then
            print_error "'${tool}' is required to patch the toolchain for glibc ${req_glibc_ver}."
            return 1
        fi
    done

    local pkg_info glibc_ver deb_name deb_url deb_sha256
    if ! pkg_info="$(resolve_glibc_pkg "${req_glibc_ver}")"; then
        print_error "No known glibc package provides glibc ${req_glibc_ver}."
        return 1
    fi
    read -r glibc_ver deb_name deb_url deb_sha256 <<< "${pkg_info}"

    local pkg_dir="${build_dir}/glibc-${glibc_ver}-pkg"
    local root_dir="${build_dir}/glibc-${glibc_ver}"
    local glibc_dir="${root_dir}/usr/lib/x86_64-linux-gnu"
    local glibc_ld="${glibc_dir}/ld-linux-x86-64.so.2"
    local deb_path="${pkg_dir}/${deb_name}"
    local deb_part="${deb_path}.part"

    # Download and unpack glibc into the build directory without touching system
    # directories. Extract to a temporary directory first so an interrupted run
    # never leaves a partial tree behind a valid-looking ELF interpreter.
    if [ ! -x "${glibc_ld}" ]; then
        if ! mkdir -p "${pkg_dir}"; then
            print_error "Failed to create ${pkg_dir}"
            return 1
        fi

        if [ -f "${deb_path}" ] && ! verify_deb_sha256 "${deb_path}" "${deb_sha256}"; then
            rm -f "${deb_path}"
        fi

        if [ ! -f "${deb_path}" ]; then
            rm -f "${deb_part}"
            print_success "Downloading glibc ${glibc_ver} package..."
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
            if ! mv -f "${deb_part}" "${deb_path}"; then
                print_error "Failed to save ${deb_path}"
                return 1
            fi
        fi

        # mv -T fails instead of moving the tree into a leftover ${root_dir}
        if ! rm -rf "${root_dir}" "${root_dir}.tmp" \
            || ! dpkg-deb -x "${deb_path}" "${root_dir}.tmp" \
            || ! mv -T "${root_dir}.tmp" "${root_dir}"; then
            rm -rf "${root_dir}.tmp"
            print_error "Failed to extract ${deb_name} into ${root_dir}"
            return 1
        fi
    fi

    # Never point the toolchain at an interpreter or libc that does not exist
    if [ ! -x "${glibc_ld}" ] || [ ! -e "${glibc_dir}/libc.so.6" ]; then
        print_error "Incomplete glibc ${glibc_ver} at ${root_dir}"
        return 1
    fi

    # Patch dynamic x86-64 ELF binaries: prepend glibc to the RPATH and, when an
    # interpreter exists, replace it. Skip files already patched so repeated runs
    # do not keep growing the RPATH.
    local bin cur_rpath
    local -a pe_args
    for bin in "${host_elfs[@]}"; do
        if ! cur_rpath="$(patchelf --print-rpath "${bin}")"; then
            print_error "Failed to read RPATH of ${bin}"
            return 1
        fi
        case ":${cur_rpath}:" in
            *":${glibc_dir}:"*) continue ;;
        esac

        pe_args=(--set-rpath "${glibc_dir}:${cur_rpath:-\$ORIGIN/../lib}")
        # --print-rpath already parsed the file, so a failure here only means it
        # has no interpreter (e.g., a shared library)
        if patchelf --print-interpreter "${bin}" > /dev/null 2>&1; then
            pe_args+=(--set-interpreter "${glibc_ld}")
        fi

        chmod u+w "${bin}" 2> /dev/null || true
        if ! patchelf "${pe_args[@]}" "${bin}"; then
            print_error "patchelf failed on ${bin}"
            return 1
        fi
    done
}
