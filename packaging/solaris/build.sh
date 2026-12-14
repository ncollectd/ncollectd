#!/bin/sh
#
# Build the IPS package of ncollectd for Solaris 11 and illumos.
#
#   packaging/solaris/build.sh [repository]
#
# Run it from the top of an unpacked release tarball. The package is
# published in a file based repository ($PWD/ips-repo by default):
#
#   pkg install -g ips-repo system/monitoring/ncollectd
#
# Environment:
#   PUBLISHER  publisher of the package (default: ncollectd)
#   VERSION    upstream version (default: first field of the VERSION file)
#   CC         C compiler (default: gcc)
#   MAKEJOBS   parallel jobs (default: number of online processors)
#
# The list of files is never written by hand: it is generated from the
# staged installation and completed by the transforms in ncollectd.p5m.

set -e

SRCDIR=`pwd`
PKGDIR="$SRCDIR/packaging/solaris"
BUILDDIR="$SRCDIR/build-solaris"
PROTO="$BUILDDIR/proto"
REPO="${1:-$SRCDIR/ips-repo}"
PUBLISHER="${PUBLISHER:-ncollectd}"
MAKEJOBS="${MAKEJOBS:-`psrinfo | wc -l | tr -d ' '`}"

if [ -z "$VERSION" ]; then
    if [ ! -f "$SRCDIR/VERSION" ]; then
        echo "VERSION is not set and there is no VERSION file" >&2
        exit 1
    fi
    VERSION=`sed -e 's/;.*//' -e 1q "$SRCDIR/VERSION"`
fi
# The component version of an FMRI is a dotted sequence of integers:
# 1.2.0-rc1 -> 1.2.0, 1.2.0+15.gabcdef0 -> 1.2.0.15
IPS_VERSION=`echo "$VERSION" | sed -e 's/-rc[0-9]*//' -e 's/+\([0-9][0-9]*\)\.g.*$/.\1/'`

CC="${CC:-gcc}"
export CC

mkdir -p "$BUILDDIR"
[ ! -d "$PROTO" ] || mv "$PROTO" "$PROTO.old.$$"

cmake -S "$SRCDIR" -B "$BUILDDIR/obj" \
    -DCMAKE_INSTALL_PREFIX:PATH=/usr \
    -DCMAKE_INSTALL_SYSCONFDIR:PATH=/etc \
    -DCMAKE_INSTALL_LOCALSTATEDIR:PATH=/var \
    -DCMAKE_INSTALL_LIBDIR:PATH=lib \
    -DENABLE_WERROR:BOOL=OFF \
    -DENABLE_ALL_PLUGINS:STRING=AUTO \
    -DPLUGIN_DB2:BOOL=OFF \
    -DPLUGIN_DCPMM:BOOL=OFF \
    -DPLUGIN_EPICS:BOOL=OFF \
    -DPLUGIN_GPU_INTEL:BOOL=OFF \
    -DPLUGIN_GPU_NVIDIA:BOOL=OFF \
    -DPLUGIN_HBA:BOOL=OFF \
    -DPLUGIN_INTEL_RDT:BOOL=OFF \
    -DPLUGIN_IPSTATS:BOOL=OFF \
    -DPLUGIN_JAVA:BOOL=OFF \
    -DPLUGIN_LPAR:BOOL=OFF \
    -DPLUGIN_MQ:BOOL=OFF \
    -DPLUGIN_NETSTAT_UDP:BOOL=OFF \
    -DPLUGIN_ORACLE:BOOL=OFF \
    -DPLUGIN_PF:BOOL=OFF \
    -DPLUGIN_SLURM:BOOL=OFF \
    -DPLUGIN_WLM:BOOL=OFF \
    -DPLUGIN_WPAR:BOOL=OFF \
    -DPLUGIN_WRITE_AMQP1:BOOL=OFF \
    -DPLUGIN_XENCPU:BOOL=OFF

cmake --build "$BUILDDIR/obj" -j "$MAKEJOBS"
DESTDIR="$PROTO" cmake --install "$BUILDDIR/obj"

# /var/run is a tmpfs, the daemon does not write a PID file under SMF.
rmdir "$PROTO/var/run"

mkdir -p "$PROTO/lib/svc/manifest/application"
cp "$PKGDIR/ncollectd.xml" "$PROTO/lib/svc/manifest/application/ncollectd.xml"

cd "$BUILDDIR"
pkgsend generate "$PROTO" | pkgfmt > ncollectd.p5m.1
pkgmogrify -DPUBLISHER="$PUBLISHER" -DIPS_VERSION="$IPS_VERSION" \
    -DHUMAN_VERSION="$VERSION" -DARCH=`uname -p` \
    ncollectd.p5m.1 "$PKGDIR/ncollectd.p5m" | pkgfmt > ncollectd.p5m.2
pkgdepend generate -md "$PROTO" ncollectd.p5m.2 | pkgfmt > ncollectd.p5m.3
pkgdepend resolve -m ncollectd.p5m.3
pkglint ncollectd.p5m.3.res

[ -d "$REPO" ] || pkgrepo create "$REPO"
pkgrepo -s "$REPO" set publisher/prefix="$PUBLISHER"
pkgsend -s "$REPO" publish -d "$PROTO" -d "$SRCDIR" ncollectd.p5m.3.res

echo "Published system/monitoring/ncollectd@$IPS_VERSION in $REPO"
