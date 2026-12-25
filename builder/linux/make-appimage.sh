#!/bin/bash
# Makes dist/BR3DS-Builder-x86_64.AppImage: the builder with its own Python, NumPy and Pillow, for any 64-bit Linux with
# glibc 2.35 or later (Ubuntu 22.04, Debian 12, Fedora 36, SteamOS). Needs curl, tar and file:
#   builder/linux/make-appimage.sh
# There is no game file in it.
set -e
command -v file >/dev/null || { echo "install the \"file\" command first (sudo apt install file)"; exit 1; }
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=${WORK:-$(mktemp -d)}; OUT=${OUT:-$ROOT/dist}
get() { # file address sha256
  [ -f "$W/$1" ] || curl -fL --retry 3 -o "$W/$1" "$2"
  echo "$3  $W/$1" | sha256sum -c --quiet
}
get python.tgz https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.13.18%2B20261215-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz \
  ff74eb4cbfedf13968cb04545b4626bbcd1c05bf976f7dbaa625cb5143ef44b7
get appimagetool https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
  ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
get runtime https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
  2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d

D=$W/AppDir; mkdir -p "$D/usr/app/builder/bin" "$D/usr/deps" "$OUT"
tar xzf "$W/python.tgz" -C "$D/usr"          # usr/python
PY=$D/usr/python/bin/python3
"$PY" -m pip install --quiet --disable-pip-version-check --no-cache-dir --only-binary :all: --target "$D/usr/deps" "numpy==2.5.5" "pillow==13.0.0"
touch "$D/usr/deps/ready"
cp -r "$ROOT/tools" "$ROOT/meta" "$D/usr/app/"
cp -r "$ROOT"/builder/{br3ds_builder.py,convert.py,lib,licenses,README.md,THIRD_PARTY.md} "$D/usr/app/builder/"
cp -r "$ROOT/builder/bin/br3ds.elf" "$ROOT/builder/bin/linux64" "$D/usr/app/builder/bin/"
chmod +x "$D"/usr/app/builder/bin/linux64/*
# what the builder never uses
L=$(echo "$D"/usr/python/lib/python3.*)
rm -rf "$D"/usr/python/{include,share} "$L"/{test,idlelib,ensurepip,turtledemo,lib2to3,site-packages/pip} "$D"/usr/deps/numpy/{tests,*/tests,f2py} \
  "$D"/usr/app/tools/{tests,wireless,.venv}
find "$D" -name __pycache__ -type d -prune -exec rm -rf {} +

cp "$ROOT/builder/linux/br3ds-builder.png" "$D/br3ds-builder.png"; ln -sf br3ds-builder.png "$D/.DirIcon"
cat > "$D/br3ds-builder.desktop" <<'DESKTOP'
[Desktop Entry]
Type=Application
Name=BR3DS Builder
Comment=Turns your copy of Buckshot Roulette into a CIA for your 3DS
Comment[fr]=Transforme ta copie de Buckshot Roulette en CIA pour ta 3DS
Exec=AppRun
Icon=br3ds-builder
Categories=Utility;
Terminal=false
DESKTOP
cat > "$D/AppRun" <<'RUN'
#!/bin/sh
here=$(dirname "$(readlink -f "$0")")
unset PYTHONHOME PYTHONPATH
export BR3DS_BUILDER_DEPS="$here/usr/deps"
exec "$here/usr/python/bin/python3" -B "$here/usr/app/builder/br3ds_builder.py" "$@"
RUN
chmod +x "$D/AppRun" "$W/appimagetool"
ARCH=x86_64 "$W/appimagetool" --appimage-extract-and-run --no-appstream --runtime-file "$W/runtime" "$D" "$OUT/BR3DS-Builder-x86_64.AppImage"
chmod +x "$OUT/BR3DS-Builder-x86_64.AppImage"; ls -lh "$OUT"
[ -n "$WORK" ] || rm -rf "$W"
