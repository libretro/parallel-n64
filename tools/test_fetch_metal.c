/* Whether this Mac's GPU lets a fragment function read what its pixel has in
 * a colour attachment, as GLideN64's N64 depth compare does on Metal: with a
 * shader Apple's own compiler makes, so that a frame which does not come out
 * can be told from a shader of ours that is wrong.
 *
 * A pass of 64x64 pixels with a colour, two R32Float images and a depth
 * draws two triangles over all of it, one after the other. The first adds 1
 * to what the images have, and so does the second: it has to read what the
 * first wrote. The images are a texture's memory once, and once the pass's
 * alone (memoryless), as the renderer has them.
 *
 *   test_fetch_metal
 *
 * It says what came out, and returns 0 whatever that is; 77 where there is
 * no Metal device. For a Mac. C89. */
#include <stdio.h>
#include <string.h>

#include <objc/message.h>
#include <objc/runtime.h>

extern id MTLCreateSystemDefaultDevice(void);

#define SEND(ret, params) ((ret (*) params)objc_msgSend)
#define SEL_OF(name) sel_registerName(name)
#define SIDE 64ul

typedef struct f_size { unsigned long width, height, depth; } f_size;
typedef struct f_origin { unsigned long x, y, z; } f_origin;
typedef struct f_color { double red, green, blue, alpha; } f_color;

static id send(id o, const char *name) { return SEND(id, (id, SEL))(o, SEL_OF(name)); }
static void set(id o, const char *name, unsigned long v) { SEND(void, (id, SEL, unsigned long))(o, SEL_OF(name), v); }
static void put(id o, const char *name, id v) { SEND(void, (id, SEL, id))(o, SEL_OF(name), v); }
static id at(id o, unsigned long i) { return SEND(id, (id, SEL, unsigned long))(o, SEL_OF("objectAtIndexedSubscript:"), i); }
static id make(const char *name) { return send((id)objc_getClass(name), "new"); }
static id string(const char *s)
{
   return SEND(id, (id, SEL, const char*))((id)objc_getClass("NSString"), SEL_OF("stringWithUTF8String:"), s);
}
static const char *reason(id error)
{
   return error ? (const char*)send(send(error, "localizedDescription"), "UTF8String") : "no reason given";
}

static const char *const source_ =
   "#include <metal_stdlib>\n"
   "using namespace metal;\n"
   "vertex float4 v(uint i [[vertex_id]]) { return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0.5, 1); }\n"
   "struct Out { float4 c [[color(0)]]; float4 a [[color(1)]]; float4 b [[color(2)]]; };\n"
   "fragment Out f(float4 a [[color(1)]], float4 b [[color(2)]]) {\n"
   "  Out o; o.a = a + 1; o.b = b + 1; o.c = float4(a.x / 4, b.x / 4, 0, 1); return o; }\n";

static id texture(id dev, unsigned long format, unsigned long storage)
{
   const id d = make("MTLTextureDescriptor");
   set(d, "setPixelFormat:", format);
   set(d, "setWidth:", SIDE);
   set(d, "setHeight:", SIDE);
   set(d, "setStorageMode:", storage);
   set(d, "setUsage:", storage == 3 ? 4 : 5);
   return SEND(id, (id, SEL, id))(dev, SEL_OF("newTextureWithDescriptor:"), d);
}

static void attach(id a, id t, int kept)
{
   f_color c;
   memset(&c, 0, sizeof(c));
   put(a, "setTexture:", t);
   set(a, "setLoadAction:", 2);
   set(a, "setStoreAction:", kept ? 1 : 0);
   SEND(void, (id, SEL, f_color))(a, SEL_OF("setClearColor:"), c);
}

static void draw(id dev, id queue, id library, int memoryless)
{
   static const unsigned long formats[3] = { 70, 55, 55 };
   const char *what = memoryless ? "with images of the pass's alone" : "with images in memory";
   const id desc = make("MTLRenderPipelineDescriptor"), pass = send((id)objc_getClass("MTLRenderPassDescriptor"),
         "renderPassDescriptor");
   id state, error = NULL, commands, encoder, targets[3], depth, back;
   const unsigned char *texel;
   f_size size;
   f_origin from;
   unsigned long i;
   put(desc, "setVertexFunction:", SEND(id, (id, SEL, id))(library, SEL_OF("newFunctionWithName:"), string("v")));
   put(desc, "setFragmentFunction:", SEND(id, (id, SEL, id))(library, SEL_OF("newFunctionWithName:"), string("f")));
   for (i = 0; i < 3; i++)
      set(at(send(desc, "colorAttachments"), i), "setPixelFormat:", formats[i]);
   set(desc, "setDepthAttachmentPixelFormat:", 252);
   state = SEND(id, (id, SEL, id, id*))(dev, SEL_OF("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
   if (!state)
   {
      printf("%s: no pipeline state: %s\n", what, reason(error));
      return;
   }
   for (i = 0; i < 3; i++)
   {
      targets[i] = texture(dev, formats[i], i && memoryless ? 3 : 2);
      if (!targets[i])
      {
         printf("%s: no such texture\n", what);
         return;
      }
      attach(at(send(pass, "colorAttachments"), i), targets[i], !i || !memoryless);
   }
   depth = texture(dev, 252, 2);
   put(send(pass, "depthAttachment"), "setTexture:", depth);
   set(send(pass, "depthAttachment"), "setLoadAction:", 2);
   back = SEND(id, (id, SEL, unsigned long, unsigned long))(dev, SEL_OF("newBufferWithLength:options:"), SIDE * SIDE * 4, 0);
   commands = send(queue, "commandBuffer");
   encoder = SEND(id, (id, SEL, id))(commands, SEL_OF("renderCommandEncoderWithDescriptor:"), pass);
   put(encoder, "setRenderPipelineState:", state);
   for (i = 0; i < 2; i++)
      SEND(void, (id, SEL, unsigned long, unsigned long, unsigned long))(encoder,
            SEL_OF("drawPrimitives:vertexStart:vertexCount:"), 3, 0, 3);
   send(encoder, "endEncoding");
   encoder = send(commands, "blitCommandEncoder");
   from.x = from.y = from.z = 0;
   size.width = size.height = SIDE;
   size.depth = 1;
   SEND(void, (id, SEL, id, unsigned long, unsigned long, f_origin, f_size, id, unsigned long, unsigned long, unsigned long))(
         encoder, SEL_OF("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
         targets[0], 0, 0, from, size, back, 0, SIDE * 4, SIDE * SIDE * 4);
   send(encoder, "endEncoding");
   send(commands, "commit");
   send(commands, "waitUntilCompleted");
   if (SEND(unsigned long, (id, SEL))(commands, SEL_OF("status")) != 4)
   {
      printf("%s: the GPU gave up on it: %s\n", what, reason(send(commands, "error")));
      return;
   }
   texel = SEND(const unsigned char*, (id, SEL))(back, SEL_OF("contents")) + (SIDE * 20 + 30) * 4;
   printf("%s: %s (a pixel is %u %u %u %u, and 64 64 0 255 where the second triangle reads what the first wrote)\n", what,
         texel[0] >= 63 && texel[0] <= 65 && texel[1] >= 63 && texel[1] <= 65 ? "works" : "DOES NOT WORK",
         texel[0], texel[1], texel[2], texel[3]);
}

int main(void)
{
   const id pool = make("NSAutoreleasePool"), dev = MTLCreateSystemDefaultDevice();
   id library, options, error = NULL;
   if (!dev)
   {
      printf("there is no Metal device\n");
      return 77;
   }
   printf("%s, of Apple's GPUs: %s\n", (const char*)send(send(dev, "name"), "UTF8String"),
         SEND(BOOL, (id, SEL, long))(dev, SEL_OF("supportsFamily:"), 1001L) ? "yes" : "no");
   options = make("MTLCompileOptions");
   set(options, "setLanguageVersion:", (2ul << 16) + 3);
   library = SEND(id, (id, SEL, id, id, id*))(dev, SEL_OF("newLibraryWithSource:options:error:"), string(source_), options,
         &error);
   if (!library)
      printf("the source was not compiled: %s\n", reason(error));
   else
   {
      const id queue = send(dev, "newCommandQueue");
      draw(dev, queue, library, 0);
      draw(dev, queue, library, 1);
   }
   send(pool, "drain");
   return 0;
}
