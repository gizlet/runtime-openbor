"""Bazel repository rule fetching SHA-256 verified Debian source packages from packages.lock.json."""

_SNAPSHOT = "https://snapshot.debian.org/archive/debian/{snapshot}/{path}"


def _debian_sources_impl(ctx):
    lock = json.decode(ctx.read(ctx.attr.lock))
    snapshot = lock["snapshot"]
    downloads = []
    files = []
    for pkg in lock.get("sources", []):
        for entry in pkg.get("files", []):
            rel = "sources/%s" % entry["name"]
            files.append(rel)
            downloads.append(ctx.download(
                url = _SNAPSHOT.format(snapshot = snapshot, path = entry["path"]),
                output = rel,
                sha256 = entry["sha256"],
                block = False,
            ))
    for dl in downloads:
        dl.wait()

    ctx.file("BUILD.bazel", """\
package(default_visibility = ["//visibility:public"])

filegroup(
    name = "sources",
    srcs = {files},
)
""".format(files = repr(files)))


debian_sources = repository_rule(
    implementation = _debian_sources_impl,
    attrs = {
        "lock": attr.label(mandatory = True, allow_single_file = True),
    },
)
