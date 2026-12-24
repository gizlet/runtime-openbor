"""Bazel rules for building OpenBOR 4.0, static bin/launch, runtime.sqfs, and VM smoke tests."""

load("@gizlet_os//devops/bazel/krun:defs.bzl", "KRUN_ATTRS", "krun_action")

SOURCE_DATE_EPOCH = 1704067200


def _forky_sysroot_impl(ctx):
    out = ctx.outputs.out
    inputs = {ctx.file.script: "build_base.sh"}
    for deb in ctx.files.debs:
        inputs[deb] = "debs/" + deb.basename
    krun_action(
        ctx,
        root_disk = ctx.file.bootstrap_rootfs,
        inputs = inputs,
        outputs = [out],
        command = [
            "/bin/sh",
            "/in/build_base.sh",
            out.basename,
            "forky",
            " ".join(ctx.attr.directories),
            "",
            "",
            "",
            "",
            "",
        ],
        env = {
            "LC_ALL": "C",
            "SOURCE_DATE_EPOCH": str(ctx.attr.source_date_epoch),
            "TZ": "UTC",
        },
        cpus = 4,
        mem = 6144,
        mnemonic = "ForkySysroot",
        progress_message = "Bootstrapping pinned Debian forky sysroot %{output}",
    )
    return [DefaultInfo(files = depset([out]))]


forky_sysroot = rule(
    implementation = _forky_sysroot_impl,
    attrs = KRUN_ATTRS | {
        "bootstrap_rootfs": attr.label(mandatory = True, allow_single_file = [".sqfs"]),
        "debs": attr.label(mandatory = True, allow_files = [".deb"]),
        "directories": attr.string_list(default = ["dev", "proc", "sys", "tmp", "run", "in", "out"]),
        "script": attr.label(default = Label("@gizlet_os//devops/bazel/debian:build_base.sh"), allow_single_file = True),
        "out": attr.output(mandatory = True),
        "source_date_epoch": attr.int(default = SOURCE_DATE_EPOCH),
    },
)


def _forky_cc_binary_impl(ctx):
    out = ctx.actions.declare_file(ctx.attr.name)
    relink_tar = ctx.actions.declare_file(ctx.attr.name + "-relink.tar")
    sources = [f for f in ctx.files.srcs if f.extension == "c"]
    if not sources:
        fail("srcs must contain at least one C file")

    out_rel = out.path.removeprefix(ctx.bin_dir.path + "/" + ctx.label.package + "/")
    relink_rel = relink_tar.path.removeprefix(ctx.bin_dir.path + "/" + ctx.label.package + "/")
    copts = " ".join(ctx.attr.copts)
    linkopts = " ".join(ctx.attr.linkopts)

    compile_cmds = []
    obj_paths = []
    for f in sources:
        obj_name = f.basename.removesuffix(".c") + ".o"
        obj_path = "/tmp/relink/app/" + obj_name
        obj_paths.append(obj_path)
        compile_cmds.append(
            "gcc {copts} -ffile-prefix-map=/in/= -c /in/{src} -o {obj}".format(
                copts = copts,
                src = f.path,
                obj = obj_path,
            ),
        )
    src_copy_cmds = [
        "cp /in/{src} /tmp/relink/app/{name}".format(src = f.path, name = f.basename)
        for f in ctx.files.srcs
    ]
    objs_str = " ".join(obj_paths)
    rel_objs_str = " ".join(['"$DIR/app/' + p.rsplit("/", 1)[-1] + '"' for p in obj_paths])

    script = """set -eu
rm -rf /tmp/relink
mkdir -p /tmp/relink/app
{compile_cmds}
{src_copy_cmds}
gcc -static -s -o /out/{out_rel} {objs_str} {linkopts}

cat <<'EOF' > /tmp/relink/relink.sh
#!/usr/bin/env sh
# Relink bin/launch object files against default or custom static glibc (LGPL-2.1 compliance).
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CC=${{CC:-gcc}}
OUT=${{1:-"$DIR/{name}"}}
if [ -n "${{GLIBC_LIBDIR:-}}" ]; then
    exec "$CC" -static -s -B "$GLIBC_LIBDIR" -L "$GLIBC_LIBDIR" -o "$OUT" {rel_objs_str} {linkopts}
fi
exec "$CC" -static -s -o "$OUT" {rel_objs_str} {linkopts}
EOF
chmod 0755 /tmp/relink/relink.sh

# Smoke-check both default relink and custom-GLIBC_LIBDIR relink paths inside sysroot.
/tmp/relink/relink.sh /tmp/relink-check-default
GLIBC_LIBDIR=/usr/lib/aarch64-linux-gnu /tmp/relink/relink.sh /tmp/relink-check-glibc
rm -f /tmp/relink-check-default /tmp/relink-check-glibc

tar --sort=name --mtime="@$SOURCE_DATE_EPOCH" --owner=0 --group=0 --numeric-owner \\
    -cf /out/{relink_rel} -C /tmp/relink .
""".format(
        compile_cmds = "\n".join(compile_cmds),
        src_copy_cmds = "\n".join(src_copy_cmds),
        out_rel = out_rel,
        objs_str = objs_str,
        linkopts = linkopts,
        name = ctx.attr.name,
        rel_objs_str = rel_objs_str,
        relink_rel = relink_rel,
    )

    krun_action(
        ctx,
        root_disk = ctx.file.sysroot,
        inputs = {f: f.path for f in ctx.files.srcs},
        outputs = [out, relink_tar],
        command = ["/bin/sh", "-ec", script],
        env = {
            "LC_ALL": "C",
            "SOURCE_DATE_EPOCH": str(ctx.attr.source_date_epoch),
            "TZ": "UTC",
        },
        cpus = 2,
        mem = 2048,
        mnemonic = "ForkyCc",
        progress_message = "Compiling static binary %{output} and relink bundle in forky sysroot",
    )
    return [
        DefaultInfo(files = depset([out]), executable = out),
        OutputGroupInfo(relink = depset([relink_tar])),
    ]


forky_cc_binary = rule(
    implementation = _forky_cc_binary_impl,
    attrs = KRUN_ATTRS | {
        "sysroot": attr.label(mandatory = True, allow_single_file = [".sqfs"]),
        "srcs": attr.label_list(mandatory = True, allow_files = [".c", ".h"]),
        "copts": attr.string_list(),
        "linkopts": attr.string_list(),
        "source_date_epoch": attr.int(default = SOURCE_DATE_EPOCH),
    },
)


def _openbor_build_impl(ctx):
    openbor_bin = ctx.outputs.openbor_bin
    test_bin = ctx.outputs.test_bin
    copyright_out = ctx.outputs.copyright_out
    inputs = {
        ctx.file.script: "build_openbor.sh",
        ctx.file.openbor_src: "openbor.tar.gz",
    }
    for idx, p in enumerate(ctx.files.patches):
        inputs[p] = "patches/%s_%s" % (("0" + str(idx))[-2:], p.basename)
    krun_action(
        ctx,
        root_disk = ctx.file.sysroot,
        inputs = inputs,
        outputs = [openbor_bin, test_bin, copyright_out],
        command = [
            "/bin/sh",
            "/in/build_openbor.sh",
            openbor_bin.basename,
            test_bin.basename,
            copyright_out.basename,
        ],
        env = {
            "LC_ALL": "C",
            "SOURCE_DATE_EPOCH": str(ctx.attr.source_date_epoch),
            "TZ": "UTC",
        },
        cpus = 4,
        mem = 4096,
        mnemonic = "BuildOpenBOR",
        progress_message = "Building OpenBOR 4.0 (ARM64 SDL2) inside forky sysroot",
    )
    return [
        DefaultInfo(files = depset([openbor_bin, copyright_out])),
        OutputGroupInfo(test_bin = depset([test_bin])),
    ]


openbor_build = rule(
    implementation = _openbor_build_impl,
    attrs = KRUN_ATTRS | {
        "sysroot": attr.label(mandatory = True, allow_single_file = [".sqfs"]),
        "openbor_src": attr.label(mandatory = True, allow_single_file = [".tar.gz"]),
        "patches": attr.label_list(allow_files = [".patch"]),
        "script": attr.label(default = Label(":build_openbor.sh"), allow_single_file = True),
        "openbor_bin": attr.output(mandatory = True),
        "test_bin": attr.output(mandatory = True),
        "copyright_out": attr.output(mandatory = True),
        "source_date_epoch": attr.int(default = SOURCE_DATE_EPOCH),
    },
)


def _runtime_sqfs_impl(ctx):
    out_sqfs = ctx.outputs.out
    inputs = {
        ctx.file.script: "build_runtime.sh",
        ctx.file.openbor_bin: "OpenBOR",
        ctx.file.openbor_copyright: "openbor.copyright",
        ctx.file.launch_bin: "launch",
    }
    krun_action(
        ctx,
        root_disk = ctx.file.sysroot,
        inputs = inputs,
        outputs = [out_sqfs],
        command = ["/bin/sh", "/in/build_runtime.sh", out_sqfs.basename],
        env = {
            "LC_ALL": "C",
            "SOURCE_DATE_EPOCH": str(ctx.attr.source_date_epoch),
            "TZ": "UTC",
        },
        cpus = 4,
        mem = 4096,
        mnemonic = "RuntimeSqfs",
        progress_message = "Packing %{output}",
    )
    return [DefaultInfo(files = depset([out_sqfs]))]


runtime_sqfs = rule(
    implementation = _runtime_sqfs_impl,
    attrs = KRUN_ATTRS | {
        "sysroot": attr.label(mandatory = True, allow_single_file = [".sqfs"]),
        "openbor_bin": attr.label(mandatory = True, allow_single_file = True),
        "openbor_copyright": attr.label(mandatory = True, allow_single_file = True),
        "launch_bin": attr.label(mandatory = True, allow_single_file = True),
        "script": attr.label(default = Label(":build_runtime.sh"), allow_single_file = True),
        "out": attr.output(mandatory = True),
        "source_date_epoch": attr.int(default = SOURCE_DATE_EPOCH),
    },
)


def _quote(value):
    return "'" + value.replace("'", "'\\''") + "'"


def _guest_path(short_path):
    return "/in/" + ("external/" + short_path[3:] if short_path.startswith("../") else short_path)


def _forky_vm_test_impl(ctx):
    files = [ctx.file.src] + ctx.files.data
    paths = {f.short_path: _guest_path(f.short_path) for f in files}
    targets = [ctx.attr.src] + ctx.attr.data
    args = []
    for arg in ctx.attr.guest_args:
        expanded = ctx.expand_location(arg, targets)
        args.append(paths.get(expanded, expanded))
    interpreter = ["python3", "-I"] if ctx.file.src.extension == "py" else ["bash"]
    run = ctx.actions.declare_file(ctx.label.name + ".krun-run")
    lines = (
        ["set -u", "export PATH=/usr/sbin:/usr/bin:/sbin:/bin"] +
        ["export %s=%s" % (k, _quote(v)) for k, v in sorted((ctx.attr.env | {"TEST_TMPDIR": "/tmp"}).items())] +
        [
            'if { [ "${KRUN_BACKEND:-}" = namespace ] || { /bin/mount -t tmpfs -o mode=1777,size=85% tmpfs /tmp && /bin/mount -t virtiofs out /out; }; } && cd /tmp; then',
            "    " + " ".join([_quote(a) for a in interpreter + [paths[ctx.file.src.short_path]] + args]),
            "    status=$?",
            "else",
            "    status=125",
            "fi",
            "echo $status > /in/.krun-status",
            "exit $status",
            "",
        ]
    )
    ctx.actions.write(run, "\n".join(lines))
    manifest = ctx.actions.declare_file(ctx.label.name + ".krun-inputs")
    entries = [(run, ".krun-run")] + [(f, paths[f.short_path][len("/in/"):]) for f in files]
    ctx.actions.write(manifest, "".join(["%s\t%s\n" % (f.short_path, dest) for f, dest in entries]))
    rootfs = ctx.file.sysroot
    launcher = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.write(launcher, "\n".join([
        "#!/bin/sh",
        "exec " + " ".join([_quote(arg) for arg in [
            ctx.executable._krun_vm.short_path,
            "--krunfw",
            ctx.file._krunfw.short_path,
            "--root-disk",
            rootfs.short_path,
            "--cpus",
            str(ctx.attr.cpus),
            "--mem",
            str(ctx.attr.mem),
            "--inputs",
            manifest.short_path,
        ]]) + ' --outputs "$TEST_TMPDIR" -- /bin/sh -c ' + _quote("{ [ -e /in/.krun-run ] || /bin/mount -t virtiofs in /in; } && exec /bin/sh /in/.krun-run"),
        "",
    ]), is_executable = True)
    runfiles = ctx.runfiles(files = files + [run, manifest, rootfs, ctx.file._krunfw]).merge(
        ctx.attr._krun_vm[DefaultInfo].default_runfiles,
    )
    return [
        DefaultInfo(executable = launcher, runfiles = runfiles),
        testing.ExecutionInfo({"no-remote": "1", "no-sandbox": "1"}),
    ]


forky_vm_test = rule(
    implementation = _forky_vm_test_impl,
    attrs = KRUN_ATTRS | {
        "sysroot": attr.label(mandatory = True, allow_single_file = [".sqfs"]),
        "src": attr.label(mandatory = True, allow_single_file = [".py", ".sh"]),
        "guest_args": attr.string_list(),
        "data": attr.label_list(allow_files = True),
        "env": attr.string_dict(),
        "cpus": attr.int(default = 4),
        "mem": attr.int(default = 4096),
    },
    test = True,
)
