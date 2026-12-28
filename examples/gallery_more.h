/* Extended gallery pages: the newer components, one page per family. */
#ifndef GALLERY_MORE_H
#define GALLERY_MORE_H

#include <cui/cui.h>

/* The theme switcher is on "system", until another theme is chosen anywhere. The pages are drawn without a
 * window too, so the app that has one applies it. */
extern bool gallery_system_theme;

int gallery_more_count(void);
const char *gallery_more_name(int page);
const char *gallery_more_icon(int page);
void gallery_more_page(cui_ctx *ui, int page);

#endif
