#include "build_info.h"

#include "firmware_version.h"

// tools/build_web.py deletes this file's object before every build, so it is compiled every time and the
// date and time belong to the latest build, not to the last change of this file.
const char kBuildDate[] = FIRMWARE_BUILD_DATE;
const char kBuildTime[] = FIRMWARE_BUILD_TIME;
