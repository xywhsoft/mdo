"""Stage additional pinned local-model recipes for platform acceptance."""

import argparse
import json
from pathlib import Path
import tarfile
import zipfile

from package_local_models import ROOT, digest, labels, pack, tool_documents, xid
from prepare_local_models import REVISION, WEIGHT_SHA, WEIGHT_SIZE, fetch

TAG = "b12477"
UPSTREAM = f"https://github.com/ggml-org/llama.cpp/releases/download/{TAG}/"
PLATFORMS = {
    "linux": ("linux-x86_64-glibc", "cpu", "llama-b12477-bin-ubuntu-x64.tar.gz", 23484699,
              "00be32c5ca059bef29cf6c9c405f4940f5c381f3fcf5810f17ae1d0d98e10f9f"),
    "cuda": ("windows-x86_64", "cuda", "llama-b12477-bin-win-cuda-13.5-x64.zip", 202865914,
             "776ab68373af73ae34e0a5bc2f62a67bb13fa0d21f8bf623d56d36b56bfc6d09"),
}
HOSTS = ["cas-bridge.xethub.hf.co", "cdn-lfs.huggingface.co", "cdn-lfs-us-1.hf.co"]
GIB = 1024**3


def row_for(target, meta, platform):
    sha = digest(target)
    return dict(file=target.name, kind=meta["kind"], platform=platform,
                size=target.stat().st_size, sha256=sha, work=xid(meta["id"]),
                version_id=xid(meta["id"] + "/" + sha))


def runtime_package(target, upstream, profile):
    platform, backend, filename, size, sha = PLATFORMS[profile]
    source = upstream / filename
    fetch(UPSTREAM + filename, source, size, sha, size)
    exe = "llama-server.exe" if backend == "cuda" else "llama-server"
    alias = f"llama-{TAG}-{profile}"
    identity = "external-tool:mdo." + alias
    needs = ("Install NVIDIA CUDA 13.5 runtime libraries on the target device." if backend == "cuda"
             else "Requires compatible glibc and libgomp on the target device.")
    manifest, tool = tool_documents(dict(
        id=alias, extension_id=identity, platform=platform, entry=exe,
        name=f"llama.cpp {TAG} {profile.upper()}", version=TAG, author="ggml authors",
        description=needs, prompt="Start llama.cpp through Settings > Local models. " + needs,
        license="MIT", commands=[dict(name=alias, entry=exe)], links=[UPSTREAM + filename]))
    files = {"extension.json": manifest, "tool.json": tool,
             "UPSTREAM.json": dict(tag=TAG, url=UPSTREAM + filename, sha256=sha)}
    if backend == "cuda":
        with zipfile.ZipFile(source) as archive:
            for entry in archive.infolist():
                name = Path(entry.filename).name
                if name.endswith(".dll") or name in (exe, "LICENSE", "LICENSE-LLVM-OpenMP"):
                    files[name] = archive.read(entry)
    else:
        with tarfile.open(source) as archive:
            for entry in archive.getmembers():
                name = Path(entry.name).name
                if name in (exe, "LICENSE") or (name.startswith(("libggml", "libllama", "libmtmd")) and ".so" in name):
                    # The extension archive carries regular files. Materialize the
                    # upstream soname aliases without preserving filesystem links.
                    files[name] = archive.extractfile(entry).read()
    if "LICENSE" not in files:
        license_path = upstream / f"llama-{TAG}-LICENSE"
        fetch(f"https://raw.githubusercontent.com/ggml-org/llama.cpp/{TAG}/LICENSE", license_path, 4096,
              "94f29bbed6a22c35b992c5c6ebf0e7c92f13b836b90f36f461c9cf2f0f1d010d", 1078)
        files["LICENSE"] = license_path.read_bytes()
    if exe not in files or "LICENSE" not in files:
        raise ValueError("The pinned release lacks its server or license")
    path = target / (alias + ".zip")
    pack(path, files)
    row = row_for(path, manifest, platform)
    if row["size"] > 512 * 1024**2:
        raise ValueError("Runtime exceeds the extension archive limit")
    runtime = dict(id=profile, ref=identity, version_id=row["version_id"], sha256=row["sha256"], engine="llama.cpp",
                   backend=backend, platform=platform, build=TAG, min_os="Windows 10 x64" if backend == "cuda" else "Linux x64 (glibc)",
                   cpu_features=["avx2"])
    if backend == "cuda":
        runtime["min_driver"] = "Compatible CUDA 13.5 driver and runtime libraries"
    return row, runtime


def asset(repo, revision, filename, size, sha, role):
    return dict(id=role, path=filename, role=role, bytes=size, sha256=sha,
                urls=[f"https://huggingface.co/{repo}/resolve/{revision}/{filename}"], redirect_hosts=HOSTS)


def recipe(target, package, runtimes, repo, revision, names, quant, files, caps, notes):
    platform = runtimes[0]["platform"]
    sizes = sum(f["bytes"] for f in files)
    license_url = f"https://huggingface.co/{repo}/blob/{revision}/LICENSE"
    profiles = []
    for runtime in runtimes:
        backend = runtime["backend"]
        hardware = "CPU" if backend == "cpu" else backend.upper()
        profiles.append(dict(
            id=runtime["id"]+"-8k", label=labels(hardware+" · 8K", hardware+" · 8K", hardware+" · 8K"),
            weight="gguf", runtime=runtime["id"], context_tokens=8192, max_output_tokens=4096, output_tokens=1024,
            parallel=1, gpu_layers=0 if backend == "cpu" else -1, capabilities=caps,
            reasoning=dict(kind="toggle" if "reasoning" in caps else "none"),
            requirements=dict(ram_bytes=sizes+2*GIB if backend=="cpu" else 2*GIB,
                              vram_bytes=0 if backend=="cpu" else sizes+GIB, disk_bytes=sizes,
                              margin_bytes=GIB//2, basis="estimate",
                              source_url=f"https://huggingface.co/{repo}/tree/{revision}", checked_at="2026-12-02", notes=notes)))
    model = dict(schema="mdo.local-model.v1", default_locale="zh-CN",
                 i18n={k: dict(name=names[k], description=notes[k]) for k in names},
                 license=dict(id="Apache-2.0", url=license_url), upstream=dict(url=f"https://huggingface.co/{repo}", revision=revision),
                 tags=[], weights=[dict(id="gguf", format="gguf", quantization=quant, files=files)], runtimes=runtimes, profiles=profiles)
    meta = dict(kind="local-models", id="local-model:mdo."+package, alias=package, name=names["en-US"], platforms=[platform],
                entry="model.json", version="1.0.0", license="Apache-2.0", author="Qwen / mdo", description=notes["en-US"])
    path = target / (package + ".zip")
    pack(path, {"extension.json": meta, "model.json": model})
    return row_for(path, meta, platform)


def build(target, upstream, include):
    target.mkdir(parents=True, exist_ok=True)
    upstream.mkdir(parents=True, exist_ok=True)
    rows = []
    sources = ROOT/"docs/build-records/2026-11-18-local-model-store-publication.json"
    existing = json.loads(sources.read_text(encoding="utf-8"))["packages"]
    windows = []
    for backend, item in zip(("cpu", "vulkan"), existing[:2]):
        windows.append(dict(id=backend, ref=f"external-tool:mdo.llama-{TAG}-windows-{backend}", version_id=item["version_id"],
                            sha256=item["sha256"], engine="llama.cpp", backend=backend, platform="windows-x86_64",
                            build=TAG, min_os="Windows 10 x64", cpu_features=["avx2"]))
    platforms = {"windows": windows}
    for profile in include:
        row, runtime = runtime_package(target, upstream, profile)
        rows.append(row)
        if profile == "cuda":
            windows.append(runtime)
        else:
            platforms[profile] = [runtime]
    starter = "Qwen/Qwen3-0.6B-GGUF"
    agent, agent_rev = "Qwen/Qwen3-4B-GGUF", "bc640142c66e1fdd12af0bd68f40445458f3869b"
    visual, visual_rev = "ggml-org/Qwen3-VL-2B-Instruct-GGUF", "ea6a11058182570be6436b9a2e4ee7f7b49f908d"
    for suffix, runtimes in platforms.items():
        if suffix != "windows" or "cuda" in include:
            rows.append(recipe(target, "qwen3-06b-"+suffix, runtimes, starter, REVISION,
                               labels("Qwen3 0.6B", "Qwen3 0.6B", "Qwen3 0.6B"), "Q8_0",
                               [asset(starter, REVISION, "Qwen3-0.6B-Q8_0.gguf", WEIGHT_SIZE, WEIGHT_SHA, "weights")],
                               ["text","tools","reasoning"], labels("轻量本地对话。", "Lightweight local chat.", "Лёгкий локальный чат.")))
        rows.append(recipe(target, "qwen3-4b-"+suffix, runtimes, agent, agent_rev,
                           labels("Qwen3 4B", "Qwen3 4B", "Qwen3 4B"), "Q4_K_M",
                           [asset(agent, agent_rev, "Qwen3-4B-Q4_K_M.gguf", 2497280256,
                                  "7485fe6f11af29433bc51cab58009521f205840f5b4ae3a32fa7f92e8534fdf5","weights")],
                           ["text","tools","reasoning"], labels("本地对话、代码和工具使用。", "Local chat, code and tool use.", "Локальный чат, код и инструменты.")))
        rows.append(recipe(target, "qwen3-vl-2b-"+suffix, runtimes, visual, visual_rev,
                           labels("Qwen3-VL 2B", "Qwen3-VL 2B", "Qwen3-VL 2B"), "Q8_0",
                           [asset(visual, visual_rev, "Qwen3-VL-2B-Instruct-Q8_0.gguf", 1834427296,
                                  "b7802e29f71a9e5b5e3f83f613df898a2204342dcea71a231ea501d481813c39","weights"),
                            asset(visual, visual_rev, "mmproj-Qwen3-VL-2B-Instruct-Q8_0.gguf", 445053056,
                                  "69066c8f279ec85ff48ab4059f6ebba0d2932ca57667f2bbdac7d9805bca9e7b","mmproj")],
                           ["text","vision"], labels("支持图片问答。", "Image question answering.", "Ответы на вопросы об изображениях.")))
    (target/"catalog.json").write_text(json.dumps(dict(schema="mdo.local-model-publication.v1", packages=rows),indent=2)+"\n",encoding="utf-8")
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--include", choices=PLATFORMS, action="append", default=[])
    args = parser.parse_args()
    print(json.dumps(build(args.output, args.upstream, list(dict.fromkeys(args.include))), indent=2))
