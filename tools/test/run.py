"""Runs the real updater/bridge.cpp and updater/main.cpp on a PC, against temporary folders."""
import hashlib, os, shutil, socket, subprocess, sys, threading, zipfile

root, out = sys.argv[1], sys.argv[2]
home, work = out + "/homebrew", out + "/work"
app_dir = home + "/PPSA09999"
helper_bin = out + "/helper"
failures = 0

def check(name, ok, extra=""):
    global failures
    failures += not ok
    print(("ok    " if ok else "FAIL  ") + name + ("" if ok else "  " + extra))

def build(link):
    """The app as if /app0 were `link`."""
    defs = [f'-DPC_HOME="{home}"', f'-DPC_WORK="{work}"', f'-DPC_LOG="{out}/update.log"',
            f'-DPC_APP="{link}"', '-DPC_PROTOCOLS="file"']
    exe = out + "/app-" + os.path.basename(link)
    subprocess.run(["clang++-18", "-std=c++20", *defs, f"-I{root}/updater", root + "/updater/bridge.cpp",
                    root + "/tools/test/app.cpp", "-lcurl", "-lminizip", "-lz", "-o", exe], check=True)
    return exe

FILES = ["eboot.bin", "sce_module/libc.prx", "assets/cacert.pem", "assets/regular.otf",
         "assets/semibold.otf", "themes/example.theme"]

def make_zip(path, version, title="PPSA09999", drop=(), extra=()):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for f in FILES:
            if f not in drop:
                z.writestr("PPSA09999/" + f, version + " " + f)
        z.writestr("PPSA09999/sce_sys/param.json", '{"titleId": "%s"}' % title)
        for name in extra:
            z.writestr(name, "x")

def install_old():
    shutil.rmtree(home, ignore_errors=True)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(home)
    make_zip(out + "/old.zip", "old")
    zipfile.ZipFile(out + "/old.zip").extractall(home)
    os.makedirs(app_dir + "/assets", exist_ok=True)
    shutil.copy(helper_bin, app_dir + "/assets/padchat-updater.bin")

def text(path):
    return open(path).read() if os.path.exists(path) else ""

def run(exe, zpath, sha=None, size=None):
    data = open(zpath, "rb").read()
    r = subprocess.run([exe, "file://" + zpath, sha or hashlib.sha256(data).hexdigest(), str(size or len(data))],
                       capture_output=True, text=True, timeout=120, cwd=out)
    return r.stdout.strip()

def untouched():
    return text(app_dir + "/eboot.bin") == "old eboot.bin" and not os.path.exists(work + "/new")

subprocess.run(["clang++-18", "-std=c++20", f'-DSXU_HOME_DIR="{home}"', f'-DSXU_WORK_DIR="{work}"',
                f'-DSXU_LOG_PATH="{out}/update.log"', "-DSXU_API_PORT=1", '-DSXU_DOWNLOADS="/nonexistent"',
                f"-I{root}/tools/test/shim", f"-I{root}/updater", root + "/updater/main.cpp",
                root + "/tools/test/helper_stubs.cpp", "-lminizip", "-lz", "-ldl", "-o", helper_bin], check=True)

inplace = build(app_dir)                 # runs from the installed folder
good = out + "/new.zip"
make_zip(good, "new")

print("-- the app installs it itself")
install_old()
r = run(inplace, good, sha="0" * 64)
check("wrong SHA-256 is refused", r.startswith("0 ") and untouched(), r)
r = run(inplace, good, size=os.path.getsize(good) + 1)
check("wrong size is refused", r.startswith("0 ") and untouched(), r)
r = run(inplace, good, size=10)
check("download longer than announced is refused", r.startswith("0 ") and untouched(), r)
for name, kw in [("zip for another title", dict(title="PPSA00000")),
                 ("zip without libc.prx", dict(drop=("sce_module/libc.prx",))),
                 ("zip without eboot.bin", dict(drop=("eboot.bin",))),
                 ("zip writing outside the folder", dict(extra=("PPSA09999/../../evil",))),
                 ("zip with extra top-level file", dict(extra=("evil",)))]:
    make_zip(out + "/bad.zip", "new", **kw)
    r = run(inplace, out + "/bad.zip")
    check(name + " is refused", r.startswith("0 ") and untouched(), r)
inode = os.stat(app_dir).st_ino
r = run(inplace, good)
check("good update installs, asks for restart", r.startswith("1"), r)
check("new files are in place", all(text(app_dir + "/" + f) == "new " + f for f in FILES))
check("the app folder itself was not replaced", os.stat(app_dir).st_ino == inode)
check("backup kept", text(work + "/previous/eboot.bin") == "old eboot.bin")
check("nothing extra in homebrew", os.listdir(home) == ["PPSA09999"], str(os.listdir(home)))

install_old()
open(home + "/PPSA09999.ffpfsc", "w").write("image")
r = run(inplace, good)
check("old .ffpfsc next to the folder is refused", "Two copies" in r and untouched(), r)

print("-- the app cannot, so the helper does it")
os.symlink(out + "/elsewhere", out + "/sandbox") if not os.path.islink(out + "/sandbox") else None
os.makedirs(out + "/elsewhere/assets", exist_ok=True)
shutil.copy(helper_bin, out + "/elsewhere/assets/padchat-updater.bin")
open(out + "/elsewhere/eboot.bin", "w").write("another copy")
other = build(out + "/sandbox")          # /app0 is not the folder in homebrew

install_old()
r = run(other, good)
check("no loader on 9021 gives a clear error", "9021" in r and untouched(), r)

srv = socket.socket()
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", 9021))
srv.listen()
procs = []

def loader():
    """Takes the program and hands the connection to the helper as stdin and stdout."""
    size = os.path.getsize(helper_bin)
    while True:
        try:
            c, _ = srv.accept()
        except OSError:
            return
        left = size
        while left:
            left -= len(c.recv(left))
        procs.append(subprocess.Popen([helper_bin], stdin=c, stdout=c, cwd=out))
        c.close()

threading.Thread(target=loader, daemon=True).start()
r = run(other, good, sha="0" * 64)
check("wrong SHA-256 is refused (helper route)", r.startswith("0 ") and untouched(), r)
for p in procs:
    p.wait(60)
r = run(other, good)
check("helper takes the download, asks the app to close", r.startswith("2"), r)
for p in procs:
    p.wait(90)
check("helper swapped the folder after the app ended", all(text(app_dir + "/" + f) == "new " + f for f in FILES))
check("backup kept (helper route)", text(work + "/previous/eboot.bin") == "old eboot.bin")

print("-- installed as a .ffpfsc image")
for p in procs:
    p.wait(90)
install_old()
shutil.rmtree(app_dir)
open(home + "/PPSA09999.ffpfsc", "w").write("old image")
r = run(other, good)
check("helper takes the download", r.startswith("2"), r)
for p in procs:
    p.wait(90)
check("image replaced by the new folder", os.listdir(home) == ["PPSA09999"]
      and all(text(app_dir + "/" + f) == "new " + f for f in FILES), str(os.listdir(home)))
check("old image kept as backup", text(work + "/previous.ffpfsc") == "old image")
srv.close()
print("%d failed" % failures)
sys.exit(1 if failures else 0)
