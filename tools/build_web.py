# PlatformIO pre-script: gzip web/ into data/www/ so `pio run -t buildfs` packs the UI.
import gzip, os, shutil
Import("env")  # noqa: F821  (provided by PlatformIO)

root = env.subst("$PROJECT_DIR")  # noqa: F821
src = os.path.join(root, "web")
dst = os.path.join(root, "data", "www")
shutil.rmtree(dst, ignore_errors=True)
os.makedirs(dst, exist_ok=True)
for name in sorted(os.listdir(src)):
    path = os.path.join(src, name)
    if not os.path.isfile(path):
        continue
    with open(path, "rb") as f, gzip.open(os.path.join(dst, name + ".gz"), "wb", compresslevel=9) as g:
        g.write(f.read())
print("web: gzipped", len(os.listdir(dst)), "files into data/www")
