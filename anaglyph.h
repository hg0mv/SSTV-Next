/* anaglyph.h - red-cyan 3D picture from one ordinary photo
 *
 * The depth is estimated: the sharp subject (and what has its colours) is cut out of the
 * blurred background and put into the screen plane with a slightly rounded body, the
 * bottom of the picture comes forward, the background goes behind. From that depth two
 * views are rendered (left and right eye) and combined as a half-colour anaglyph:
 * red = brightness of the left view, green and blue = the right view.
 * Red filter on the left eye.
 */
#ifndef ANAGLYPH_H
#define ANAGLYPH_H

#include "image.h"

/* level 1..3: weak, normal, strong depth; returns a new picture of the same size (NULL: no memory) */
image *anaglyph_make(const image *src, int level);

#endif
