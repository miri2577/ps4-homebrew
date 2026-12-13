// GLES2-Header: PS4 (Piglet) oder PC (SDL2).
#pragma once

#if defined(PK_PS4)
#include <stdint.h>              // Pigletv2VSH.h braucht das
#include <orbis/Pigletv2VSH.h>  // definiert __PIGLET__ und bindet EGL/GLES2 ein
#else
#include <SDL2/SDL_opengles2.h>
#endif
