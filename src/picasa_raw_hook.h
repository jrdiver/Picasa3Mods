#pragma once

#include <cstdint>

bool InstallPicasaRawHook(uintptr_t picasaBase);
bool InstallPhotoViewerRawHooks(uintptr_t photoViewerBase);
bool IsLibRawActive();
void ShutdownPicasaRawHelper();
