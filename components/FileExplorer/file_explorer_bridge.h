// Sound component for ui/screens.c (C). Defined in FileExplorer.cpp.
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool FileExplorer_audio_supported(const char *name);	// by extension
bool FileExplorer_audio_play(const char *path);				// fopen() path
void FileExplorer_audio_stop(void);
bool FileExplorer_audio_playing(void);

#ifdef __cplusplus
}
#endif
