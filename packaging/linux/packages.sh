#!/bin/bash
# Собирает .deb и .rpm из готовой папки AppDir: packages.sh <AppDir> <версия> <куда>
set -euo pipefail
app=$(cd "$1" && pwd); version=$2; mkdir -p "$3"; out=$(cd "$3" && pwd); name=aristocrat-video-converter
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; root=$work/root
mkdir -p "$root"/{opt,usr/bin,usr/share/applications,usr/share/icons/hicolor/256x256/apps,DEBIAN}
cp -a "$app" "$root/opt/$name"
printf '#!/bin/sh\nexec /opt/%s/AppRun "$@"\n' "$name" > "$root/usr/bin/$name"; chmod 755 "$root/usr/bin/$name"
sed "s/^Exec=.*/Exec=$name %F/" "$app/usr/share/applications/$name.desktop" > "$root/usr/share/applications/$name.desktop"
cp "$app/usr/share/icons/hicolor/256x256/apps/$name.png" "$root/usr/share/icons/hicolor/256x256/apps/"
chmod -R u+rwX,go+rX,go-w "$root"
cat > "$root/DEBIAN/control" <<C
Package: $name
Version: $version
Architecture: amd64
Maintainer: Aristocrat TEAM
Depends: libc6, libgl1, libvulkan1
Section: video
Priority: optional
Installed-Size: $(du -sk "$root/opt" | cut -f1)
Description: Конвертация, восстановление и апскейл видео
C
dpkg-deb --root-owner-group -Zxz -z6 --threads-max=0 -b "$root" "$out/${name}_${version}_amd64.deb" >/dev/null 2>&1 \
  || dpkg-deb --root-owner-group -Zxz -z6 -b "$root" "$out/${name}_${version}_amd64.deb" >/dev/null
rm -rf "$root/DEBIAN"
cat > "$work/p.spec" <<C
Name: $name
Version: $version
Release: 1
Summary: Конвертация, восстановление и апскейл видео
License: Proprietary
AutoReqProv: no
Requires: vulkan-loader
%global __os_install_post %{nil}
%global debug_package %{nil}
%global _build_id_links none
%define _binary_payload w6T0.xzdio
%description
Конвертер видео и аудио.
%install
cp -a "$root/." %{buildroot}/
%files
/opt/$name
/usr/bin/$name
/usr/share/applications/$name.desktop
/usr/share/icons/hicolor/256x256/apps/$name.png
C
rpmbuild -bb --quiet --target x86_64 --define "_topdir $work/rpm" "$work/p.spec"
cp "$work"/rpm/RPMS/x86_64/*.rpm "$out/$name-$version.x86_64.rpm"
