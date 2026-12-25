/* Lodestone's native-control boundary. Protolith draws the widget.
 * Weststar still clips, transforms and composites it in stacking order. */
#ifndef LODE_WIDGETS_H
#define LODE_WIDGETS_H
#include "gfx.h"
#include "dom.h"

void lode_place_widget(gfx_t *, const ns_node *, double, double, double, double);
void lode_slider(gfx_t *, int, double, double, double, double, double, double, double);

#endif
