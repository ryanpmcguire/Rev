// stb_image_write, included once per translation unit.
//
// Same reason as StbImage.h: Clever moves a `#define X_IMPLEMENTATION` + include
// block to the top of the module's .cpp and leaves the include in the .hpp,
// which that .cpp then includes, so the implementation would be compiled twice.
// This guard makes the second include a no-op. Used only by OS/Window/Capture.win.ixx.
#ifndef REV_STB_IMAGE_WRITE_H
#define REV_STB_IMAGE_WRITE_H
#include <stb/stb_image_write.h>
#endif
