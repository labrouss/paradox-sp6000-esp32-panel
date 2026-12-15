# PlatformIO pre-script: gzip web/ into data/www/ so `pio run -t buildfs` packs the UI.
import gzip, hashlib, os, re, shutil
Import("env")  # noqa: F821  (provided by PlatformIO)

root = env.subst("$PROJECT_DIR")  # noqa: F821
src = os.path.join(root, "web")
dst = os.path.join(root, "data", "www")
shutil.rmtree(dst, ignore_errors=True)
os.makedirs(dst, exist_ok=True)
hashes = {}
for name in os.listdir(src):
    with open(os.path.join(src, name), "rb") as f:
        hashes[name] = hashlib.sha1(f.read()).hexdigest()[:10]

def bust(html):
    # /app.js -> /app.js?v=<hash> so phones never run a stale cached script after an update
    return re.sub(r'(href|src)="/([\w.-]+)"', lambda m: '%s="/%s?v=%s"' % (m.group(1), m.group(2), hashes.get(m.group(2), "0")), html)

for name in sorted(os.listdir(src)):
    path = os.path.join(src, name)
    if not os.path.isfile(path):
        continue
    with open(path, "rb") as f:
        data = f.read()
    if name == "index.html":
        data = bust(data.decode()).encode()
    with gzip.open(os.path.join(dst, name + ".gz"), "wb", compresslevel=9) as g:
        g.write(data)
print("web: gzipped", len(os.listdir(dst)), "files into data/www")
