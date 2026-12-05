/* BD Recorder version: the one place to change it. The git tag is v<version>.
 * Rule (checked by the release CI): the last number counts 1, 2, 3 ... 100;
 * after x.y.100 comes x.(y+1).0; after x.100.100 comes (x+1).0.0.
 * Each release goes up exactly one step. */
#pragma once
#define BDREC_VER_MAJOR 0
#define BDREC_VER_MINOR 0
#define BDREC_VER_PATCH 2
#define BDREC_VERSION_STR "0.0.2"
#define BDREC_VERSION_W   L"0.0.2"
