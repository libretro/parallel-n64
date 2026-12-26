/* Every shader the renderers write, as D3D11 DXBC and as D3D12 DXIL: what
 * test_gliden64_spirv checks as SPIR-V goes through spv_dxbc.c and
 * spv_dxil.c. Each DXBC container is checked by a DXBC reader
 * (DX_CHECK_DXBC, a command given the file's name: tools/ci/dxbc_check.sh,
 * dxbc-spirv then spirv-val), each DXIL container by Microsoft's validator
 * (DX_CHECK_DXIL: tools/ci/dxil_check.sh, DirectXShaderCompiler's dxv).
 * Interlock is left out: the D3D renderers do not use it. The container
 * digest is held to DirectXShaderCompiler's. C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vk_spirv.h>
#include <vk_shaders.h>
#include "../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_shaders.h"
#include "../mupen64plus-video-rice/src/RiceVkShaders.h"
#include "../mupen64plus-video-gln64/src/gln64VkShaders.h"
#include "../mupen64plus-video-gliden64/src/Graphics/D3DContext/dx_shader.h"
#include "../mupen64plus-video-gliden64/src/Graphics/D3DContext/dx_quads.h"
#include "../mupen64plus-video-gliden64/src/Graphics/D3DContext/dxil_writer.h"

static spv_module  module_;
static void       *scratch_, *dxil_scratch_;
static dx_blob     blob_;
static dx_bindings bind_;
static unsigned    checked, failures;
static const char *check_cmd, *check_dxil_cmd;

/* a container written to @file and read by @cmd; 0 when it passes */
static int read_back(const char *cmd, const char *file, const dx_blob *blob, const char *what,
      const uint32_t *words, unsigned count)
{
   char line[512];
   FILE *f = fopen(file, "wb");
   if (!f)
   {
      printf("FAIL cannot write\n");
      return 1;
   }
   fwrite(blob->data, 1, blob->size, f);
   fclose(f);
   sprintf(line, "%s %s", cmd, file);
   if (system(line) == 0)
      return 0;
   printf("FAIL %s (%s)\n", what, file);
   sprintf(line, "cp %s dx_failed_%u_%s", file, failures + 1, file);
   if (failures < 8 && system(line) != 0)
      printf("could not keep it\n");
   f = fopen("dx_failed.spv", "wb");
   if (f)
   {
      fwrite(words, 4, count, f);
      fclose(f);
   }
   return 1;
}

static int only_dxil; /* what no Direct3D 11 renderer has */

static void check(const uint32_t *words, unsigned count, const char *what)
{
   int bad = 0;
   checked++;
   if (!words)
   {
      printf("FAIL %s: SPIR-V did not fit\n", what);
      failures++;
      return;
   }
   if (only_dxil)
      bad = 0;
   else if (dxbc_from_spirv(scratch_, words, count, &bind_, &blob_))
   {
      printf("FAIL %s: not translated to DXBC (refused at line %d)\n", what, dxbc_refused_at(scratch_));
      bad = 1;
   }
   else if (check_cmd)
      bad = read_back(check_cmd, "dx_check.dxbc", &blob_, what, words, count);
   if (dxil_from_spirv(dxil_scratch_, words, count, &bind_, &blob_))
   {
      printf("FAIL %s: not translated to DXIL (refused at line %d)\n", what, dxil_refused_at(dxil_scratch_));
      bad = 1;
   }
   else if (check_dxil_cmd)
      bad |= read_back(check_dxil_cmd, "dx_check.dxil", &blob_, what, words, count);
   if (bad)
   {
      FILE *f = fopen("dx_failed.spv", "wb");
      if (f)
      {
         fwrite(words, 4, count, f);
         fclose(f);
      }
      failures++;
   }
}

/* A compute shader written with the DXIL writer alone, of what
 * parallel-RDP's need of it and no vertex or pixel shader does: a thread
 * group, raw buffers read and written by offset, a loop (values that
 * depend on the block control came from, one of them an instruction after
 * its use), a switch, an atomic, a barrier and the integer dx.ops. The
 * validator and dxil-spirv must both take it. */
static void compute_module(void)
{
   dxil_module *m = (dxil_module*)malloc(dxil_module_size());
   dxil_ref args[10], h_in, h_out, x, y, i, i_next, sum, sum_next, v, c;
   uint32_t phi_i, phi_sum, sw;
   const uint32_t none = 0; /* (it has no SPIR-V to keep beside a failure) */
   unsigned in, out;
   enum { B_ENTRY = 0, B_LOOP, B_BODY, B_DONE, B_CASE0, B_CASE1, B_OTHER, B_END };

   checked++;
   if (!m)
   {
      failures++;
      return;
   }
   dxil_begin(m, 5);
   dxil_thread_group(m, 8, 8, 1);
   in = dxil_srv_raw(m, 0);
   out = dxil_uav_raw(m, 0);

   /* entry */
   args[0] = dxil_i32(m, DXIL_OP_CREATE_HANDLE);
   args[1] = dxil_i8(m, DXIL_CLASS_SRV);
   args[2] = dxil_i32(m, (int32_t)in);
   args[3] = dxil_i32(m, 0);
   args[4] = dxil_i1(m, 0);
   h_in = dxil_call(m, DXIL_FN_CREATE_HANDLE, args, 5);
   args[1] = dxil_i8(m, DXIL_CLASS_UAV);
   args[2] = dxil_i32(m, (int32_t)out);
   h_out = dxil_call(m, DXIL_FN_CREATE_HANDLE, args, 5);
   args[0] = dxil_i32(m, DXIL_OP_THREAD_ID);
   args[1] = dxil_i32(m, 0);
   x = dxil_call(m, DXIL_FN_THREAD_ID, args, 2);
   args[1] = dxil_i32(m, 1);
   y = dxil_call(m, DXIL_FN_THREAD_ID, args, 2);
   dxil_br(m, B_LOOP);

   /* loop: the sum of four words read at x * 4 + i * 4 */
   i = dxil_phi(m, DXIL_T_I32, 2, &phi_i);
   sum = dxil_phi(m, DXIL_T_I32, 2, &phi_sum);
   dxil_br_if(m, dxil_cmp(m, DXIL_ICMP_ULT, i, dxil_i32(m, 4)), B_BODY, B_DONE);

   /* body */
   args[0] = dxil_i32(m, DXIL_OP_BUFFER_LOAD);
   args[1] = h_in;
   args[2] = dxil_binop(m, DXIL_SHL, dxil_binop(m, DXIL_ADD, x, i), dxil_i32(m, 2));
   args[3] = dxil_undef(m, DXIL_T_I32);
   v = dxil_extract(m, dxil_call(m, DXIL_FN_BUFFER_LOAD_I, args, 4), 0);
   sum_next = dxil_binop(m, DXIL_ADD, sum, v);
   i_next = dxil_binop(m, DXIL_ADD, i, dxil_i32(m, 1));
   dxil_br(m, B_LOOP);
   dxil_phi_from(m, phi_i, 0, dxil_i32(m, 0), B_ENTRY);
   dxil_phi_from(m, phi_i, 1, i_next, B_BODY);
   dxil_phi_from(m, phi_sum, 0, y, B_ENTRY);
   dxil_phi_from(m, phi_sum, 1, sum_next, B_BODY);

   /* done: three ways by the sum's low bits */
   dxil_switch(m, dxil_binop(m, DXIL_AND, sum, dxil_i32(m, 3)), B_OTHER, 2, &sw);
   dxil_switch_case(m, sw, 0, 0, B_CASE0);
   dxil_switch_case(m, sw, 1, 1, B_CASE1);

   /* case 0: the integer dx.ops, stored */
   args[0] = dxil_i32(m, DXIL_OP_UMIN);
   args[1] = sum;
   args[2] = x;
   v = dxil_call(m, DXIL_FN_BINARY_I, args, 3);
   args[0] = dxil_i32(m, DXIL_OP_COUNT_BITS);
   args[1] = v;
   v = dxil_call(m, DXIL_FN_UNARY_BITS, args, 2);
   /* (a field of the sum put into it: dx.op.tertiary) */
   args[0] = dxil_i32(m, DXIL_OP_UMAD);
   args[1] = v;
   args[2] = sum;
   args[3] = y;
   v = dxil_call(m, DXIL_FN_TERTIARY_I, args, 4);
   args[0] = dxil_i32(m, DXIL_OP_FIRST_BIT_HI);
   args[1] = v;
   c = dxil_call(m, DXIL_FN_UNARY_BITS, args, 2);
   v = dxil_binop(m, DXIL_UREM, dxil_binop(m, DXIL_UDIV, v, dxil_binop(m, DXIL_OR, c, dxil_i32(m, 1))), dxil_i32(m, 7));
   args[0] = dxil_i32(m, DXIL_OP_BFREV);
   args[1] = v;
   v = dxil_call(m, DXIL_FN_UNARY_I, args, 2);
   args[0] = dxil_i32(m, DXIL_OP_BUFFER_STORE);
   args[1] = h_out;
   args[2] = dxil_binop(m, DXIL_SHL, x, dxil_i32(m, 2));
   args[3] = dxil_undef(m, DXIL_T_I32);
   args[4] = v;
   args[5] = dxil_undef(m, DXIL_T_I32);
   args[6] = dxil_undef(m, DXIL_T_I32);
   args[7] = dxil_undef(m, DXIL_T_I32);
   args[8] = dxil_i8(m, 1);
   dxil_call(m, DXIL_FN_BUFFER_STORE_I, args, 9);
   dxil_br(m, B_END);

   /* case 1: an atomic or into the word */
   args[0] = dxil_i32(m, DXIL_OP_ATOMIC_BINOP);
   args[1] = h_out;
   args[2] = dxil_i32(m, DXIL_ATOMIC_OR);
   args[3] = dxil_binop(m, DXIL_SHL, y, dxil_i32(m, 2));
   args[4] = dxil_undef(m, DXIL_T_I32);
   args[5] = dxil_undef(m, DXIL_T_I32);
   args[6] = dxil_binop(m, DXIL_LSHR, sum, dxil_i32(m, 1));
   dxil_call(m, DXIL_FN_ATOMIC_BINOP, args, 7);
   dxil_br(m, B_END);

   /* any other: where the thread is in its group, exchanged for what
    * the word held if that was the group's number */
   args[0] = dxil_i32(m, DXIL_OP_GROUP_ID);
   args[1] = dxil_i32(m, 0);
   v = dxil_call(m, DXIL_FN_GROUP_ID, args, 2);
   args[0] = dxil_i32(m, DXIL_OP_THREAD_ID_IN_GROUP);
   args[1] = dxil_i32(m, 1);
   c = dxil_call(m, DXIL_FN_THREAD_ID_IN_GROUP, args, 2);
   args[0] = dxil_i32(m, DXIL_OP_FLAT_THREAD_ID_IN_GROUP);
   c = dxil_binop(m, DXIL_XOR, c, dxil_call(m, DXIL_FN_FLAT_THREAD_ID_IN_GROUP, args, 1));
   args[0] = dxil_i32(m, DXIL_OP_ATOMIC_CMPXCHG);
   args[1] = h_out;
   args[2] = dxil_binop(m, DXIL_SHL, y, dxil_i32(m, 2));
   args[3] = dxil_undef(m, DXIL_T_I32);
   args[4] = dxil_undef(m, DXIL_T_I32);
   args[5] = v;
   args[6] = c;
   dxil_call(m, DXIL_FN_ATOMIC_CMPXCHG, args, 7);
   dxil_br(m, B_END);

   /* end */
   args[0] = dxil_i32(m, DXIL_OP_BARRIER);
   args[1] = dxil_i32(m, DXIL_BARRIER_UAV_GROUP);
   dxil_call(m, DXIL_FN_BARRIER, args, 2);
   dxil_ret(m);

   if (dxil_finish(m, &blob_))
   {
      printf("FAIL compute module: not written\n");
      failures++;
   }
   else if (check_dxil_cmd && read_back(check_dxil_cmd, "dx_check.dxil", &blob_, "compute module", &none, 0))
      failures++;
   free(m);
}

/* The digest against DirectXShaderCompiler's ComputeHashRetail, over
 * bytes i * 7 + 3 after the header: lengths ending in one block's
 * padding, needing a second for it, and several blocks long. */
static int digest_ok(void)
{
   static const struct { unsigned size; uint8_t digest[16]; } want[3] = {
      {75,{0xdd,0x57,0x71,0x1e,0x3e,0x12,0xfe,0x7e,0x84,0xc2,0xf4,0x7e,0xde,0x42,0x66,0x41}},
      {84,{0xc1,0xf5,0x4b,0x1b,0x56,0x4c,0x9a,0xd3,0x15,0xe1,0x6f,0x47,0xb5,0xff,0xcb,0x18}},
      {300,{0x08,0xdd,0x78,0xa2,0x42,0xc4,0x0f,0xa0,0x65,0x0c,0x7a,0x81,0x48,0xbc,0x84,0xb9}}
   };
   uint8_t buf[300];
   unsigned i, k;
   for (k = 0; k < 3; k++)
   {
      for (i = 0; i < sizeof(buf); i++)
         buf[i] = (uint8_t)(i * 7 + 3);
      dx_container_digest(buf, want[k].size);
      if (memcmp(buf + 4, want[k].digest, 16))
      {
         printf("FAIL container digest of %u bytes\n", want[k].size);
         return 0;
      }
   }
   return 1;
}

static int rnd(int n) { return rand() % n; }

static void random_stage(int *ops)
{
   int n = rnd(4) + 1, i;
   for (i = 0; i < 4; i++)
      ops[i] = -1;
   if (rnd(4) == 0)
   {
      ops[0] = (4 << 8) | rnd(21);
      ops[1] = rnd(21);
      ops[2] = rnd(21);
      return;
   }
   ops[0] = rnd(21);
   for (i = 1; i < n; i++)
      ops[i] = ((rnd(3) + 1) << 8) | rnd(21);
}

int main(int argc, char **argv)
{
   vkr_shader_config cfg;
   unsigned          count = 0;
   const uint32_t   *words;
   unsigned          bits;
   int               filter, msaa, i, k, randoms;

   randoms   = argc > 1 ? atoi(argv[1]) : 40;
   if (!digest_ok())
      return 1;
   check_cmd = getenv("DX_CHECK_DXBC");
   check_dxil_cmd = getenv("DX_CHECK_DXIL");
   if (!spv_init(&module_))
      return 1;
   scratch_ = malloc(dxbc_scratch_size());
   dxil_scratch_ = malloc(dxil_scratch_size());
   if (!scratch_ || !dxil_scratch_)
      return 1;

   memset(&bind_, DX_NONE, sizeof(bind_));
   for (k = 0; k < DX_MAX_BINDINGS; k++)
   {
      bind_.srv[k]     = (uint8_t)k;
      bind_.sampler[k] = (uint8_t)k;
      bind_.uav[k]     = (uint8_t)(1 + k);
   }
   bind_.cbv[0]   = 1;
   bind_.push_cbv = 0;
   bind_.flip_cbv = 2;

   memset(&cfg, 0, sizeof(cfg));
   cfg.noise_width  = 640;
   cfg.noise_height = 580;

   words = glitch64_vk_vertex(&module_, &count);
   check(words, count, "glitch64 vertex");
   words = glitch64_vk_fragment(&module_, 0, NULL, &count);
   check(words, count, "glitch64 combiner");
   words = glitch64_vk_fragment(&module_, 1, NULL, &count);
   check(words, count, "glitch64 depth image");
   words = rice_vk_vertex(&module_, &count);
   check(words, count, "rice vertex");
   words = rice_vk_fragment(&module_, &count);
   check(words, count, "rice combiner");
   words = gln64_vk_vertex(&module_, 0, &count);
   check(words, count, "gln64 vertex");
   words = gln64_vk_vertex(&module_, 1, &count);
   check(words, count, "gln64 vertex, zhack");
   words = gln64_vk_fragment(&module_, 0, &count);
   check(words, count, "gln64 combiner");
   words = gln64_vk_fragment(&module_, 1, &count);
   check(words, count, "gln64 combiner, 3-point");
   for (i = 0; i < randoms; i++)
   {
      int key[G64VK_KEY_WORDS];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLITCH64_IN_COUNT);
      key[16] = rnd(1 << 10) & ~G64VK_COPY;
      sprintf(what, "glitch64 own combiner %d", i);
      words = glitch64_vk_fragment(&module_, 0, key, &count);
      check(words, count, what);
   }
   for (i = 0; i < randoms; i++)
   {
      int key[GLN64_VK_KEY];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLN64_VK_INPUTS);
      key[16] = rnd(1 << 10);
      sprintf(what, "gln64 own combiner %d", i);
      words = gln64_vk_fragment_own(&module_, key, &count);
      check(words, count, what);
   }
   for (i = 0; i < randoms; i++)
   {
      int key[RICE_VK_KEY];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(2 * RICE_VK_INPUTS);
      key[16] = rnd(1 << 8) | (rnd(2) ? RICE_VK_FOG : 0) | (rnd(2) ? RICE_VK_ALPHA : 0);
      sprintf(what, "rice own combiner %d", i);
      words = rice_vk_fragment_own(&module_, key, &count);
      check(words, count, what);
   }

   for (bits = 0; bits < 32; bits++)
   {
      cfg.legacy_blending      = (bits & 1) != 0;
      cfg.noise                = (bits & 2) != 0;
      cfg.fragment_depth_write = (bits & 4) != 0;
      cfg.n64_depth_compare    = (bits & 8) != 0;
      cfg.enable_lod           = (bits & 16) != 0;
      cfg.interlock            = 0;
      for (filter = 0; filter < 4; filter++)
      {
         cfg.filter_mode = filter;
         cfg.three_point = (filter & 1) == 0;
         for (msaa = 0; msaa <= 4; msaa += 4)
         {
            vkr_combiner_desc desc;
            char what[64];
            cfg.msaa = msaa;
            memset(&desc, 0, sizeof(desc));
            sprintf(what, "generic bits %u filter %d msaa %d", bits, filter, msaa);
            words = vkr_write_combiner(&module_, &cfg, &desc, 1, &count);
            check(words, count, what);
         }
      }
   }

   cfg.msaa = 2;
   for (i = 0; i < randoms; i++)
   {
      vkr_combiner_desc desc;
      char what[64];
      int cycle = rnd(4);

      memset(&desc, 0, sizeof(desc));
      for (k = 0; k < 4; k++)
         random_stage(&desc.ops[k * 4]);
      desc.flags = rnd(1 << 12) | (cycle << VKR_CF_CYCLE_SHIFT);
      cfg.legacy_blending      = rnd(2);
      cfg.noise                = rnd(2);
      cfg.fragment_depth_write = rnd(2);
      cfg.n64_depth_compare    = rnd(2);
      cfg.enable_lod           = rnd(2);
      cfg.filter_mode          = rnd(4);
      cfg.three_point          = (cfg.filter_mode & 1) == 0;
      cfg.interlock            = 0;
      sprintf(what, "combiner %d", i);
      words = vkr_write_combiner(&module_, &cfg, &desc, 0, &count);
      check(words, count, what);
   }

   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      char what[32];
      sprintf(what, "vertex %d", k);
      words = vkr_write_vertex(&module_, &cfg, k, &count);
      check(words, count, what);
   }
   for (bits = 0; bits < 8; bits++)
   {
      cfg.fragment_depth_write = (bits & 1) != 0;
      cfg.n64_depth_compare    = (bits & 2) != 0;
      cfg.three_point          = (bits & 4) != 0;
      for (k = 0; k < VKR_FS_COUNT; k++)
      {
         char what[32];
         sprintf(what, "special %d bits %u", k, bits);
         words = vkr_write_special(&module_, &cfg, k, &count);
         check(words, count, what);
      }
   }

   /* the generic program and the vertex shaders where Direct3D 12 pushes
    * what its pipelines would have */
   only_dxil = 1;
   for (bits = 0; bits < 8; bits++)
   {
      vkr_combiner_desc desc;
      char what[48];
      cfg.folded               = 1 + (int)(bits & 1);
      cfg.fragment_depth_write = (bits & 2) != 0;
      cfg.writers              = (bits & 4) != 0;
      cfg.n64_depth_compare    = 0;
      memset(&desc, 0, sizeof(desc));
      sprintf(what, "generic, folded, bits %u", bits);
      words = vkr_write_combiner(&module_, &cfg, &desc, 1, &count);
      check(words, count, what);
      for (k = 0; k < VKR_VS_COUNT; k++)
      {
         sprintf(what, "vertex %d, folded %d", k, cfg.folded);
         words = vkr_write_vertex(&module_, &cfg, k, &count);
         check(words, count, what);
      }
   }
   only_dxil = cfg.folded = cfg.writers = 0;

   /* the D3D renderers' own */
   for (k = 0; k < DXQ_COUNT; k++)
   {
      unsigned samples;
      for (samples = 1; samples <= (k == DXQ_FS_COLOR_RESOLVE ? 8u : 1u); samples <<= 1)
      {
         char what[48];
         sprintf(what, "d3d quad shader %d, %u samples", k, samples);
         words = dxq_write(&module_, k, samples, &count);
         check(words, count, what);
      }
   }

   compute_module();

   /* and the motion pass for a frontend's temporal upscaler */
   for (k = DXQ_MOTION_VS; k <= DXQ_MOTION_BESIDE_FS; k++)
   {
      words = dxq_write_motion(&module_, k, &count);
      check(words, count, k == DXQ_MOTION_FS || k >= DXQ_MOTION_WRITER_FS ? "motion fragment shader" : "motion vertex shader");
   }

   spv_free(&module_);
   dx_blob_free(&blob_);
   free(scratch_);
   free(dxil_scratch_);
   remove("dx_check.dxbc");
   remove("dx_check.dxil");
   if (failures)
   {
      printf("dx shaders: %u of %u failed\n", failures, checked);
      return 1;
   }
   printf("dx shaders: %u translated to DXBC (%s) and DXIL (%s)\n", checked,
         check_cmd ? "read back" : "not read back", check_dxil_cmd ? "validated" : "not validated");
   return 0;
}
