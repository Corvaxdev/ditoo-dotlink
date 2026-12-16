"""Pin OpenAI Live ESP32 and its ESP-IDF 6 dependencies outside the firmware tree."""
from pathlib import Path
import hashlib, os, shutil, subprocess, sys, tarfile, urllib.request, zipfile

PIN = "fdfcc74afdaaab7c452ad2e7d8f2c62b5a02bd7e"
sdk = Path(os.environ["LIVE_ESP32_SDK"]).resolve()
deps = Path(os.environ["LIVE_PEER_DEPS_DIR"]).resolve()
idf = Path(os.environ["IDF_PATH"]).resolve()
deps.mkdir(parents=True, exist_ok=True)

def run(*args, cwd=None):
    subprocess.run(args, cwd=cwd, check=True)

def archive(name, url, sha):
    path = deps / name
    if not path.exists():
        with urllib.request.urlopen(url, timeout=100) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != sha:
            raise RuntimeError("Archive mismatch: " + name)
        path.write_bytes(data)
    if hashlib.sha256(path.read_bytes()).hexdigest() != sha:
        raise RuntimeError("Archive mismatch: " + name)
    return path

if not sdk.exists():
    run("git", "init", "-q", sdk)
    run("git", "fetch", "-q", "--depth=1", "https://github.com/openai/openai-live-esp32.git", PIN, cwd=sdk)
    run("git", "checkout", "-q", "--detach", "FETCH_HEAD", cwd=sdk)
if subprocess.check_output(["git","rev-parse","HEAD"], cwd=sdk).decode().strip() != PIN:
    raise RuntimeError("Unexpected SDK revision")
run("git", "diff", "--quiet", "HEAD", "--", "components", "packages", "tools", cwd=sdk)
sys.path.insert(0, str(sdk / "tools"))
from prepare_peer import PINS, prepare_sctp_srtp
from prepare_mbedtls import RELEASES, PATCHES

# Keep the checkout pristine. The adapter exposes session counters and waits
# for the handset before submitting the SDK's optional one-shot greeting.
adapter = deps / "live_esp32"
patch_file = Path(__file__).with_name("live_decisions.patch")
adapter_stamp = deps / "ditoolive.adapter"
revision = PIN + " " + hashlib.sha256(patch_file.read_bytes()).hexdigest()
if not adapter_stamp.exists() or adapter_stamp.read_text() != revision or not adapter.is_dir():
    shutil.copytree(sdk/"components/live_esp32", adapter, dirs_exist_ok=True)
    for path in (adapter/"live_esp32.cpp", adapter/"include/live_esp32.h"):
        path.write_bytes(path.read_bytes().replace(b"\r\n",b"\n"))
    local_patch = deps / "live_decisions.patch"
    local_patch.write_bytes(patch_file.read_bytes().replace(b"\r\n",b"\n"))
    run("git","apply","--check",local_patch,cwd=adapter)
    run("git","apply",local_patch,cwd=adapter)
    adapter_stamp.write_text(revision)

# Keep the single WakeNet model in app flash. No changes to the S3 partition
# table, NVS or separate model image are needed. Format: ESP-SR pack_model.py.
def prepare_wake():
    import struct
    for name, release, digest in (
        ("dl_fft", "0.8.0", "cedcd03d08a9d2884e5b01c7eb746ee9649d3d1b017f64b299de43b3914ffb0b"),
        ("esp-dl", "3.3.13", "2766f71637c72d66a7d1a6b03889635d65f0955fce4273a940b9ee540ef0f2fa"),
        ("esp-sr", "2.6.2", "215cebbab0d4017952f8ab1e75a50a961dc7206c4ba6ec042b14597dd8c38a58"),
    ):
        dest = deps/name
        stamp = dest/".prepared"
        revision = digest if name == "dl_fft" else digest + ":wn10-s3-v1"
        if stamp.exists() and stamp.read_text() == revision:
            continue
        url = f"https://components-file.espressif.com/components/espressif/{name}/{release}/espressif__{name}-v{release}.zip"
        with zipfile.ZipFile(archive(name+".zip", url, digest)) as z:
            if name == "esp-dl":
                z.extractall(dest)
                # The upstream component builds vision unconditionally. Only
                # audio is used here, so leave out image sources and JPEG.
                cmake = dest/"CMakeLists.txt"
                original = cmake.read_text()
                marker = "idf_component_register(SRC_DIRS"
                if original.count(marker) != 1:
                    raise RuntimeError("Unexpected ESP-DL component layout")
                cmake.write_text(original.replace(marker,
                    'list(FILTER src_dirs EXCLUDE REGEX "vision/")\n'
                    'list(REMOVE_ITEM requires esp_new_jpeg esp_driver_jpeg esp_driver_ppa)\n' + marker))
            elif name != "esp-sr":
                z.extractall(dest)
            else:
                z.extractall(dest, [p for p in z.namelist() if p.startswith(
                    ("include/esp32s3/", "lib/esp32s3/", "src/", "tool/esp-sr-req.yml", "LICENSE"))])
                model = "wn10_ru_privetesp"
                # ESP-SR movemodel.py selects PIE p1 on ESP32-S3.
                files = {"wn10_data": "wn10_data_p1", "_MODEL_INFO_": "_MODEL_INFO_p1"}
                header = struct.pack("<I32sI", 1, model.encode(), len(files))
                offset = len(header) + 40*len(files)
                data = bytearray(-offset % 16)
                for f, source in files.items():
                    content = z.read(f"model/wakenet_model/{model}/{source}")
                    header += struct.pack("<32sII", f.encode(), offset+len(data), len(content))
                    data.extend(content)
                    data.extend(bytes(-len(data) % 4))
                (dest/"privetesp.bin").write_bytes(header + data)
        stamp.write_text(revision)

prepare_wake()

# The SDK's integration patches are revision-specific. Never weaken its
# minimum-version or peer fingerprint checks to fit a vendor binary.
version, sha = RELEASES[4]
mark = deps / "ditoolive.version"
stamp = PIN + " " + str(idf) + " " + version
if mark.exists() and mark.read_text() == stamp:
    print("Live dependencies ready", stamp)
    sys.exit(0)
if mark.exists():
    raise RuntimeError("Select a fresh staging directory for new dependencies")
for name, component, digest in [
    ("espressif__cjson", "cjson/1.7.19~2/espressif__cjson-v1.7.19_2.zip",
     "2e13f18fa612d85eeec4001dee87b246beac64cf019bc28d4c4e2e1910adc7f1"),
    ("esp_audio_codec", "esp_audio_codec/2.7.0/espressif__esp_audio_codec-v2.7.0.zip",
     "359981fbfc8b7d46c987582dd25e8b3680576f6b079261f997ab57773afdc529"),
]:
    path = archive(name+".zip", "https://components-file.espressif.com/components/espressif/"+component, digest)
    with zipfile.ZipFile(path) as z:
        z.extractall(deps/name)
if not (deps/"sctp.ready").exists():
    for name,(repo,commit,digest) in PINS.items():
        path = archive(name+".tar.gz", f"https://codeload.github.com/{repo}/tar.gz/{commit}", digest)
        if not (deps/name).exists():
            with tarfile.open(path) as tar:
                root = tar.getmembers()[0].name.split("/")[0]
                tar.extractall(deps, filter="data")
            (deps/root).rename(deps/name)
    prepare_sctp_srtp(deps)
    (deps/"sctp.ready").write_text(PIN)
# Windows-compatible version of the upstream prepare_crypto staging. Use
# a private component directory instead of requiring a privileged symlink.
path = archive("mbed4.tar.bz2", f"https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-{version}/mbedtls-{version}.tar.bz2", sha)
component = idf / "components/mbedtls"
wrapper = deps / "mbedtls"
shutil.copytree(component, wrapper, dirs_exist_ok=True,
                ignore=lambda p,n: {"mbedtls",".git"} if Path(p)==component else {".git"})
with tarfile.open(path) as tar:
    tar.extractall(deps,filter="data")
src = deps / ("mbedtls-"+version)
patch = deps / "mbedtls-port.patch"
patch.write_bytes((PATCHES / ("mbedtls-"+version+"-esp.patch")).read_bytes().replace(b"\r\n",b"\n"))
run("git","apply","--check",patch,cwd=src)
run("git","apply","--whitespace=nowarn",patch,cwd=src)
run("cmake",f"-DPEER_MBEDTLS_SOURCE_DIR={src}","-P",PATCHES/"mbedtls-empty-name.cmake")
src.rename(wrapper/"mbedtls")
mark.write_text(stamp)
print("Live dependencies ready",stamp)
