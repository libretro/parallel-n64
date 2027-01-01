/* A cut-out edge in the shaders of the renderers that draw by a GPU. C89.
 *
 * Where the coverage times the alpha cuts out, the RDP draws from one of a
 * pixel's eight samples on, an eighth of the alpha. Of an edge (and not of what
 * is blended by the alpha) the VI then softens the outermost N64 pixel by its
 * coverage. Nothing does here. So a flat alpha is drawn from an eighth on, and
 * an edge from further in the sharper it is, from a quarter of the alpha a
 * pixel on at half of it: its outermost pixels have the color of the texels
 * that are cut out, often black, and would show as a rim. (Giving them that of
 * the texels that are not was tried: it is further from what the RDP draws.)
 *
 * edge is the size of an N64 pixel in pixels here, across and down, 0 where
 * the alpha test is no edge's. Without derivatives an edge is at half. */
#ifndef RDP_EDGE_H
#define RDP_EDGE_H

/* before all but #version: GLSL ES 1.00 has derivatives by this alone */
#define RDP_EDGE_EXTENSION \
   "#ifdef GL_OES_standard_derivatives \n" \
   "#extension GL_OES_standard_derivatives : enable \n" \
   "#endif \n"

/* the least alpha that is drawn, of the alpha test's ref (highp and mediump
 * are to be known) */
#define RDP_EDGE_GLSL \
   "highp float edgeLeast(highp float alpha, highp float ref, highp vec2 edge) { \n" \
   "  if (edge.x <= 0.0) return ref; \n" \
   "#if defined(GL_ES) && !defined(GL_OES_standard_derivatives) && __VERSION__ < 300 \n" \
   "  return max(ref, 0.5); \n" \
   "#else \n" \
   "  highp vec2 d = abs(vec2(dFdx(alpha), dFdy(alpha))) * edge; \n" \
   "  return max(ref, min(0.125 + 1.5 * (max(d.x, d.y) + 0.4 * min(d.x, d.y)), 0.5)); \n" \
   "#endif \n" \
   "} \n"

#endif
