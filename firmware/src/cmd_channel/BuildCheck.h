#pragma once

#include <stddef.h>

#include "MyMesh.h"

// Was this file compiled for the firmware it ended up in?
//
// The Bluetooth and the USB firmware lay out MeshCore's MyMesh differently (they are built
// with different settings). The module's files reach into MyMesh, so an object file compiled
// for one variant and linked into the other reads its data at wrong places - without any
// error from the compiler or the linker. That can happen: PlatformIO keeps the object files
// of sources that lie outside its project in a folder all environments share (see
// scripts/build.ps1, which therefore compiles the module anew for every variant).
//
// MyMesh.cpp, which is always compiled for its own environment, notes the size of MyMesh
// (one line of hooks.patch). A file that includes this header compares that with the size it
// was compiled for itself.

extern const size_t MYMESH_SIZE_AS_BUILT;

inline bool builtForThisFirmware() {
  return MYMESH_SIZE_AS_BUILT == sizeof(MyMesh);
}
