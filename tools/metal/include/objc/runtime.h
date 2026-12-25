/* objc/runtime.h: as much of the Objective-C runtime as
 * mtl_renderer.c and lrhost_metal.c use, for the stand-in for Metal (../mtlsim.h). */
#ifndef MTLSIM_OBJC_RUNTIME_H
#define MTLSIM_OBJC_RUNTIME_H

typedef struct objc_object *id;
typedef struct objc_object *Class;
typedef struct objc_selector *SEL;
typedef signed char BOOL;

SEL   sel_registerName(const char *name);
Class objc_getClass(const char *name);

#endif
