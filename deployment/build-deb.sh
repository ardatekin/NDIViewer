#!/bin/bash

# --- Configuration ---
QT_PATH="/home/arda/Qt/6.8.2/gcc_64"
PROJECTS_PATH="/home/arda/PROJECTS/NDIViewer"
PKGDIR="ndi-viewer"

# Extract fields from control file
VERSION=$(grep '^Version:' $PKGDIR/DEBIAN/control | awk '{print $2}')
ARCH=$(grep '^Architecture:' $PKGDIR/DEBIAN/control | awk '{print $2}')
PKGNAME=$(grep '^Package:' $PKGDIR/DEBIAN/control | awk '{print $2}')

# Construct output filename
OUTPUT="${PKGNAME}_${VERSION}_${ARCH}.deb"

# Copy Qt and ICU libraries (expand braces)
cp ${QT_PATH}/lib/libQt6{Core,Gui,Widgets,Multimedia,Network,DBus,XcbQpa}.so.6 \
   ${QT_PATH}/lib/libicu*.so.73 \
   ${PROJECTS_PATH}/deployment/${PKGDIR}/usr/lib/ndi-viewer/

# Copy NDI .so + symlinks (preserve links explicitly)
cp -d ${PROJECTS_PATH}/NDI/lib/x86_64-linux-gnu/libndi.so* \
      ${PROJECTS_PATH}/deployment/${PKGDIR}/usr/lib/ndi-viewer/

# --- Copy Qt platform plugins ---
cp -r ${QT_PATH}/plugins/platforms \
   ${PROJECTS_PATH}/deployment/${PKGDIR}/usr/lib/ndi-viewer/

# --- Remove unwanted Wayland plugins ---
rm -f ${PROJECTS_PATH}/deployment/${PKGDIR}/usr/lib/ndi-viewer/platforms/libqwayland*.so

# Build the package
dpkg-deb -Zgzip --build "$PKGDIR" "$OUTPUT"

echo "✅ Built $OUTPUT"
