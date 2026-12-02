#ifndef __TEXT_SANITIZE_H__
#define __TEXT_SANITIZE_H__

#include <stddef.h>

// Copy `src` into `dst` while removing characters the 16 px CJK font cannot
// render (emoji, control codes, unsupported code points).  Always NUL
// terminates when dst_size > 0.
void text_sanitize(const char *src, char *dst, size_t dst_size);

#endif
