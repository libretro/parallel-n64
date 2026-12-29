#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#include <boolean.h>
#include <retro_miscellaneous.h>

#include "Common.h"
#include "gles2N64.h"
#include "OpenGL.h"
#include "gln64Scale.h"
#include "N64.h"
#include "gSP.h"
#include "gDP.h"
#include "Textures.h"
#include "FrameBuffer.h"
#include "ShaderCombiner.h"
#include "gln64VkValues.h"
#include "VI.h"
#include "RSP.h"
#include "Config.h"

#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/RDP/rdp_texrect.h"
#include "../../Graphics/RSP/gSP_state.h"
#include "../../Graphics/RSP/rsp_clip.h"

GLInfo OGL;

static bool m_bFlatColors;

int OGL_IsExtSupported( const char *extension )
{
   const GLubyte *extensions = NULL;
   const GLubyte *start;
   GLubyte *where, *terminator;

   where = (GLubyte *) strchr(extension, ' ');
   if (where || *extension == '\0')
      return 0;

   extensions = glGetString(GL_EXTENSIONS);

   if (!extensions) return 0;

   start = extensions;
   for (;;)
   {
      where = (GLubyte *) strstr((const char *) start, extension);
      if (!where)
         break;

      terminator = where + strlen(extension);
      if (where == start || *(where - 1) == ' ')
         if (*terminator == ' ' || *terminator == '\0')
            return 1;

      start = terminator;
   }

   return 0;
}

static void _initStates(void)
{
   GLN_Disable(CULL_FACE);
   GLN_EnableVertexAttribArray( SC_POSITION );
   GLN_Enable(DEPTH_TEST);
   GLN_DepthFunc( GL_ALWAYS );
   GLN_DepthMask( GL_FALSE );
   GLN_Enable(SCISSOR_TEST);

   GLN_DepthRange(0.0f, 1.0f);
   /* a decal's: at what its surface's slope is over a few pixels */
   GLN_PolygonOffset(-3.0f, -3.0f);
   GLN_Viewport(0, OGL_GetHeightOffset(), OGL_GetScreenWidth(), OGL_GetScreenHeight());

   GLN_ClearColor( 0.0f, 0.0f, 0.0f, 0.0f);
   GLN_Clear( GL_COLOR_BUFFER_BIT);

   srand( time(NULL) );
}

void OGL_UpdateScale(void)
{
   if (gln64VI.width == 0 || gln64VI.height == 0)
      return;
   OGL.scaleX = gln64_scale(OGL_GetScreenWidth(), gln64VI.width);
   OGL.scaleY = gln64_scale(OGL_GetScreenHeight(), gln64VI.height);
}

uint32_t OGL_GetScreenWidth(void)
{
   return config.screen.width;
}

uint32_t OGL_GetScreenHeight(void)
{
   return config.screen.height;
}

float OGL_GetScaleX(void)
{
   return OGL.scaleX;
}

float OGL_GetScaleY(void)
{
   return OGL.scaleY;
}

uint32_t OGL_GetHeightOffset(void)
{
   return OGL.heightOffset;
}



void OGL_Stop(void)
{
   LOG(LOG_MINIMAL, "Stopping OpenGL\n");

   Combiner_Destroy();
   TextureCache_Destroy();
}

static void _updateCullFace(void)
{
   if (gSP.geometryMode & G_CULL_BOTH)
   {
      GLN_Enable(CULL_FACE);

      if (gSP.geometryMode & G_CULL_BACK)
         GLN_CullFace(GL_BACK);
      else
         GLN_CullFace(GL_FRONT);
   }
   else
      GLN_Disable(CULL_FACE);
}

/* TODO/FIXME - not complete yet */
static void _updateViewport(void)
{
   const uint32_t VI_height = gln64VI.height;
   const float scaleX = OGL_GetScaleX();
   const float scaleY = OGL_GetScaleY();
   float Xf = gSP.viewport.vscale[0] < 0 ? (gSP.viewport.x + gSP.viewport.vscale[0] * 2.0f) : gSP.viewport.x;
   const GLint X = gln64_pixels(Xf, scaleX);
   const GLint Y = gSP.viewport.vscale[1] < 0 ? gln64_pixels(gSP.viewport.y + gSP.viewport.vscale[1] * 2.0f, scaleY) : gln64_pixels(VI_height - (gSP.viewport.y + gSP.viewport.height), scaleY);

   GLN_Viewport(X,
         Y + OGL_GetHeightOffset(),
         MAX(gln64_pixels(gSP.viewport.width, scaleX), 0),
         MAX(gln64_pixels(gSP.viewport.height, scaleY), 0));

	gSP.changed &= ~CHANGED_VIEWPORT;
}

static void _updateDepthUpdate(void)
{
   if (gDP.otherMode.depthUpdate)
      GLN_DepthMask(GL_TRUE);
   else
      GLN_DepthMask(GL_FALSE);
}

static void _updateScissor(struct FrameBuffer *_pBuffer)
{
   uint32_t heightOffset, screenHeight;
   float scaleX, scaleY;
   float SX0 = gDP.scissor.ulx;
   float SX1 = gDP.scissor.lrx;

   if (_pBuffer == NULL)
   {
      scaleX       = OGL_GetScaleX();
      scaleY       = OGL_GetScaleY();
      heightOffset = OGL_GetHeightOffset();
      screenHeight = gln64VI.height;
   }
   else
   {
      scaleX       = _pBuffer->m_scaleX;
      scaleY       = _pBuffer->m_scaleY;
      heightOffset = 0;
      screenHeight = (_pBuffer->m_height == 0) ? gln64VI.height : _pBuffer->m_height;
   }

#if 0
	if (ogl.isAdjustScreen() && gSP.viewport.width < gDP.colorImage.width && gDP.colorImage.width > gln64VI.width * 98 / 100)
		_adjustScissorX(SX0, SX1, ogl.getAdjustScale());
#endif

   GLN_Scissor(
         gln64_pixels(SX0, scaleX),
         gln64_pixels(screenHeight - gDP.scissor.lry, scaleY) + (GLint)heightOffset,
         MAX(gln64_pixels(SX1 - gDP.scissor.ulx, scaleX), 0),
         MAX(gln64_pixels(gDP.scissor.lry - gDP.scissor.uly, scaleY), 0)
         );
	gDP.changed &= ~CHANGED_SCISSOR;
}

static void _setBlendMode(void)
{
	const uint32_t blendmode = gDP.otherMode.l >> 16;
	// 0x7000 = CVG_X_ALPHA|ALPHA_CVG_SEL|FORCE_BL
	if (gDP.otherMode.alphaCvgSel != 0 && (gDP.otherMode.l & 0x7000) != 0x7000) {
		switch (blendmode) {
		case 0x4055: // Mario Golf
		case 0x5055: // Paper Mario intro clr_mem * a_in + clr_mem * a_mem
			GLN_Enable(BLEND);
			GLN_BlendFunc(GL_ZERO, GL_ONE);
			break;
		default:
			GLN_Disable(BLEND);
		}
		return;
	}

	if (gDP.otherMode.forceBlender != 0 && gDP.otherMode.cycleType < G_CYC_COPY) {
		GLN_Enable(BLEND);

		switch (blendmode)
		{
			// Mace objects
			case 0x0382:
			// Mace special blend mode, see GLSLCombiner.cpp
			case 0x0091:
			// 1080 Sky
			case 0x0C08:
			// Used LOTS of places
			case 0x0F0A:
			//DK64 blue prints
			case 0x0302:
			// Bomberman 2 special blend mode, see GLSLCombiner.cpp
			case 0xA500:
			//Sin and Punishment
			case 0xCB02:
			// Battlezone
			// clr_in * a + clr_in * (1-a)
			case 0xC800:
			// Conker BFD
			// clr_in * a_fog + clr_fog * (1-a)
			// clr_in * 0 + clr_in * 1
			case 0x07C2:
			case 0x00C0:
			//ISS64
			case 0xC302:
			// Donald Duck
			case 0xC702:
				GLN_BlendFunc(GL_ONE, GL_ZERO);
				break;

			case 0x0F1A:
				if (gDP.otherMode.cycleType == G_CYC_1CYCLE)
					GLN_BlendFunc(GL_ONE, GL_ZERO);
				else
					GLN_BlendFunc(GL_ZERO, GL_ONE);
				break;

			//Space Invaders
			case 0x0448: // Add
			case 0x055A:
				GLN_BlendFunc( GL_ONE, GL_ONE );
				break;

			case 0xc712: // Pokemon Stadium?
			case 0xAF50: // LOT in Zelda: MM
			case 0x0F5A: // LOT in Zelda: MM
			case 0x0FA5: // Seems to be doing just blend color - maybe combiner can be used for this?
			case 0x5055: // Used in Paper Mario intro, I'm not sure if this is right...
				//clr_in * 0 + clr_mem * 1
				GLN_BlendFunc( GL_ZERO, GL_ONE );
				break;

			case 0x5F50: //clr_mem * 0 + clr_mem * (1-a)
				GLN_BlendFunc( GL_ZERO, GL_ONE_MINUS_SRC_ALPHA );
				break;

			case 0xF550: //clr_fog * a_fog + clr_mem * (1-a)
			case 0x0150: // spiderman
			case 0x0550: // bomberman 64
			case 0x0D18: //clr_in * a_fog + clr_mem * (1-a)
				GLN_BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
				break;

			case 0xC912: //40 winks, clr_in * a_fog + clr_mem * 1
				GLN_BlendFunc(GL_SRC_ALPHA, GL_ONE);
				break;

			case 0x0040: // Fzero
			case 0xC810: // Blends fog
			case 0xC811: // Blends fog
			case 0x0C18: // Standard interpolated blend
			case 0x0C19: // Used for antialiasing
			case 0x0050: // Standard interpolated blend
			case 0x0051: // Standard interpolated blend
			case 0x0055: // Used for antialiasing
				GLN_BlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
				break;

         case 0x5000: // V8 explosions
            GLN_BlendFunc(GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA);
            break;

			default:
				LOG(LOG_VERBOSE, "Unhandled blend mode=%x", gDP.otherMode.l >> 16);
				/* neither P nor M the memory's: what is there does not show */
				if (gDP.otherMode.cycleType == G_CYC_1CYCLE && gDP.otherMode.c1_m1a != 1 && gDP.otherMode.c1_m2a != 1)
					GLN_BlendFunc( GL_ONE, GL_ZERO );
				else
					GLN_BlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
				break;
		}
	}
   else if ((config.generalEmulation.hacks & hack_pilotWings) != 0 && (gDP.otherMode.l & 0x80) != 0) { //CLR_ON_CVG without FORCE_BL
		GLN_Enable(BLEND);
		GLN_BlendFunc(GL_ZERO, GL_ONE);
	}
   /* TODO/FIXME: update */
   else if ((config.generalEmulation.hacks & hack_blastCorps) != 0 && gSP.texture.on == 0 /* && currentCombiner()->usesTex() */)
   {
      // Blast Corps
		GLN_Enable(BLEND);
		GLN_BlendFunc(GL_ZERO, GL_ONE);
	}
   else
   {
		GLN_Disable(BLEND);
	}
}

static void _updateStates(void)
{
   static uint32_t modes;
   float offsetS, offsetT;

   if (gDP.otherMode.cycleType == G_CYC_COPY)
      Combiner_Set(EncodeCombineMode(0, 0, 0, TEXEL0, 0, 0, 0, TEXEL0, 0, 0, 0, TEXEL0, 0, 0, 0, TEXEL0), -1);
   else if (gDP.otherMode.cycleType == G_CYC_FILL)
      Combiner_Set(EncodeCombineMode(0, 0, 0, SHADE, 0, 0, 0, 1, 0, 0, 0, SHADE, 0, 0, 0, 1), -1);
   else
      Combiner_Set(gDP.combine.mux, -1);

   if (gSP.changed & CHANGED_GEOMETRYMODE)
   {
      _updateCullFace();
		gSP.changed &= ~CHANGED_GEOMETRYMODE;
   }

   if (gDP.changed & CHANGED_RENDERMODE || gDP.changed & CHANGED_CYCLETYPE)
   {
      if (((gSP.geometryMode & G_ZBUFFER) || gDP.otherMode.depthSource == G_ZS_PRIM) && gDP.otherMode.cycleType <= G_CYC_2CYCLE)
      {
         if (gDP.otherMode.depthCompare != 0)
         {
            switch (gDP.otherMode.depthMode)
            {
               case ZMODE_OPA:
                  GLN_Disable(POLYGON_OFFSET_FILL);
                  GLN_DepthFunc(GL_LEQUAL);
                  break;
               case ZMODE_INTER:
                  GLN_Disable(POLYGON_OFFSET_FILL);
                  GLN_DepthFunc(GL_LEQUAL);
                  break;
               case ZMODE_XLU:
                  // Max || Infront;
                  GLN_Disable(POLYGON_OFFSET_FILL);
                  if (gDP.otherMode.depthSource == G_ZS_PRIM && gln64_prim_depth() == 1.0f)
                     // Max
                     GLN_DepthFunc(GL_LEQUAL);
                  else
                     // Infront
                     GLN_DepthFunc(GL_LESS);
                  break;
               case ZMODE_DEC:
                  GLN_Enable(POLYGON_OFFSET_FILL);
                  GLN_DepthFunc(GL_LEQUAL);
                  break;
            }
         }
         else
         {
            GLN_Disable(POLYGON_OFFSET_FILL);
            GLN_DepthFunc(GL_ALWAYS);
         }

         _updateDepthUpdate();

         GLN_Enable(DEPTH_TEST);
#ifdef NEW
         if (!GBI.isNoN())
            GLN_Disable(DEPTH_CLAMP);
#endif
      }
      else
      {
         GLN_Disable(DEPTH_TEST);
#ifdef NEW
         if (!GBI.isNoN())
            GLN_Enable(DEPTH_CLAMP);
#endif
      }
   }

   if ((gDP.changed & (CHANGED_RENDERMODE | CHANGED_CYCLETYPE)))
   {
      SC_SetUniform1f(uAlphaRef, ShaderCombiner_AlphaRef());
      ShaderCombiner_UpdateFogColor();
   }

   if (gDP.changed & CHANGED_SCISSOR)
      _updateScissor(FrameBuffer_GetCurrent());

   if (gSP.changed & CHANGED_VIEWPORT)
      _updateViewport();

	if (gSP.changed & CHANGED_LIGHT)
		ShaderCombiner_UpdateLightParameters();

   if (modes != TextureCache_Modes())
   {
      modes = TextureCache_Modes();
      gDP.changed |= CHANGED_TILE;
   }

   if ((gSP.changed & CHANGED_TEXTURE) || (gDP.changed & CHANGED_TILE) || (gDP.changed & CHANGED_TMEM))
   {
      //For some reason updating the texture cache on the first frame of LOZ:OOT causes a NULL Pointer exception...
      if (scProgramCurrent)
      {
         if (scProgramCurrent->usesT0)
         {
            TextureCache_Update(0);
            SC_ForceUniform2f(uTexOffset[0], gSP.textureTile[0]->fuls, gSP.textureTile[0]->fult);
            SC_ForceUniform2f(uCacheShiftScale[0], cache.current[0]->shiftScaleS, cache.current[0]->shiftScaleT);
            SC_ForceUniform2f(uCacheScale[0], cache.current[0]->scaleS, cache.current[0]->scaleT);
            TextureCache_Offset(cache.current[0], &offsetS, &offsetT);
            SC_ForceUniform2f(uCacheOffset[0], offsetS, offsetT);
         }
         //else TextureCache_ActivateDummy(0);

         //Note: enabling dummies makes some F-zero X textures flicker.... strange.

         if (scProgramCurrent->usesT1)
         {
            TextureCache_Update(1);
            SC_ForceUniform2f(uTexOffset[1], gSP.textureTile[1]->fuls, gSP.textureTile[1]->fult);
            SC_ForceUniform2f(uCacheShiftScale[1], cache.current[1]->shiftScaleS, cache.current[1]->shiftScaleT);
            SC_ForceUniform2f(uCacheScale[1], cache.current[1]->scaleS, cache.current[1]->scaleT);
            TextureCache_Offset(cache.current[1], &offsetS, &offsetT);
            SC_ForceUniform2f(uCacheOffset[1], offsetS, offsetT);
         }
         //else TextureCache_ActivateDummy(1);
         ShaderCombiner_UpdateThreePoint();
      }
   }

   if ((gDP.changed & (CHANGED_RENDERMODE | CHANGED_CYCLETYPE)))
   {
      _setBlendMode();
      gDP.changed &= ~(CHANGED_RENDERMODE | CHANGED_CYCLETYPE);
   }

   gDP.changed &= CHANGED_TILE | CHANGED_TMEM;
   gSP.changed &= CHANGED_TEXTURE | CHANGED_MATRIX;
}

void OGL_DrawTriangle(struct SPVertex *vertices, int v0, int v1, int v2)
{
}

static void OGL_SetColorArray(void)
{
   if (scProgramCurrent->usesCol || (scProgramCurrent->vk_flags & GLN64_VK_FOG) || gDP.otherMode.c1_m1b == 2)
      GLN_EnableVertexAttribArray(SC_COLOR);
   else
      GLN_DisableVertexAttribArray(SC_COLOR);
}

static void OGL_SetTexCoordArrays(void)
{
   if (OGL.renderState == RS_TRIANGLE)
   {
      GLN_DisableVertexAttribArray(SC_TEXCOORD1);
      if (scProgramCurrent->usesT0 || scProgramCurrent->usesT1)
         GLN_EnableVertexAttribArray(SC_TEXCOORD0);
      else
         GLN_DisableVertexAttribArray(SC_TEXCOORD0);
   }
   else
   {
      if (scProgramCurrent->usesT0)
         GLN_EnableVertexAttribArray(SC_TEXCOORD0);
      else
         GLN_DisableVertexAttribArray(SC_TEXCOORD0);

      if (scProgramCurrent->usesT1)
         GLN_EnableVertexAttribArray(SC_TEXCOORD1);
      else
         GLN_DisableVertexAttribArray(SC_TEXCOORD1);
   }
}

static void OGL_prepareDrawTriangle(bool _dma)
{
   bool updateColorArrays, updateArrays;
   if (gSP.changed || gDP.changed)
      _updateStates();

   updateArrays = OGL.renderState != RS_TRIANGLE;

   if (updateArrays || scProgramChanged)
   {
      OGL.renderState = RS_TRIANGLE;
      OGL_SetColorArray();
      OGL_SetTexCoordArrays();
      GLN_DisableVertexAttribArray(SC_TEXCOORD1);
      SC_ForceUniform1f(uRenderState, RS_TRIANGLE);
   }

   updateColorArrays = m_bFlatColors != (!__RSP.bLLE && (gSP.geometryMode & (G_SHADE | G_SHADING_SMOOTH)) != (G_SHADE | G_SHADING_SMOOTH));
   if (updateColorArrays)
      m_bFlatColors = !m_bFlatColors;

   if (updateArrays)
   {
      struct SPVertex *pVtx = (struct SPVertex*)&OGL.triangles.vertices[0];
      GLN_VertexAttribPointer(SC_POSITION, 4, GL_FLOAT, GL_FALSE, sizeof(struct SPVertex), &pVtx->x);
      if (m_bFlatColors)
         GLN_VertexAttribPointer(SC_COLOR, 4, GL_FLOAT, GL_FALSE, sizeof(struct SPVertex), &pVtx->flat_r);
      else
         GLN_VertexAttribPointer(SC_COLOR, 4, GL_FLOAT, GL_FALSE, sizeof(struct SPVertex), &pVtx->r);
      GLN_VertexAttribPointer(SC_TEXCOORD0, 2, GL_FLOAT, GL_FALSE, sizeof(struct SPVertex), &pVtx->s);
   }
   else if (updateColorArrays)
   {
      struct SPVertex *pVtx = (struct SPVertex*)&OGL.triangles.vertices[0];
      if (m_bFlatColors)
         GLN_VertexAttribPointer(SC_COLOR, 4, GL_FLOAT, GL_FALSE, sizeof(struct SPVertex), &pVtx->flat_r);
      else
         GLN_VertexAttribPointer(SC_COLOR, 4, GL_FLOAT, GL_FALSE, sizeof(struct SPVertex), &pVtx->r);
   }
}

/* a strip of @_numVtx, or with @_list so many of triangles */
void OGL_DrawLLETriangle(uint32_t _numVtx, bool _list)
{
   struct FrameBuffer * pCurrentBuffer;
   float scaleX, scaleY;
   uint32_t i;
	if (_numVtx == 0)
		return;

	gSP.changed &= ~CHANGED_GEOMETRYMODE; // Don't update cull mode
	OGL_prepareDrawTriangle(false);
	GLN_Disable(CULL_FACE);

	pCurrentBuffer = FrameBuffer_GetCurrent();

	if (pCurrentBuffer == NULL)
   {
      GLN_Viewport( 0, OGL_GetHeightOffset(), OGL_GetScreenWidth(), OGL_GetScreenHeight());
   }
	else
		GLN_Viewport(0, 0, gln64_pixels(pCurrentBuffer->m_width, pCurrentBuffer->m_scaleX),
				gln64_pixels(pCurrentBuffer->m_height, pCurrentBuffer->m_scaleY));

	scaleX = pCurrentBuffer != NULL ? 1.0f / pCurrentBuffer->m_width : gln64VI.rwidth;
	scaleY = pCurrentBuffer != NULL ? 1.0f / pCurrentBuffer->m_height : gln64VI.rheight;

	for (i = 0; i < _numVtx; ++i)
   {
      struct SPVertex *vtx = (struct SPVertex*)&OGL.triangles.vertices[i];

      vtx->HWLight = 0;
      vtx->x  = vtx->x * (2.0f * scaleX) - 1.0f;
      vtx->x *= vtx->w;
      vtx->y  = vtx->y * (-2.0f * scaleY) + 1.0f;
      vtx->y *= vtx->w;
      vtx->z *= vtx->w;

      if (gDP.otherMode.texturePersp == 0 && !__RSP.bLLE)
      {
         vtx->s *= 2.0f;
         vtx->t *= 2.0f;
      }
   }

	GLN_DrawArrays(_list ? GL_TRIANGLES : GL_TRIANGLE_STRIP, 0, _numVtx);
	OGL.triangles.num = 0;

#if 0
	frameBufferList().setBufferChanged();
#endif
	gSP.changed |= CHANGED_VIEWPORT | CHANGED_GEOMETRYMODE;
}

/* The sprite in the first four vertices */
void OGL_DrawSprite(void)
{
   const bool point = TextureCache_PointSampled();

   OGL.sprite = true;
   if (point)
      gSP.changed |= CHANGED_TEXTURE;
   OGL_DrawLLETriangle(4, false);
   OGL.sprite = false;
   if (point)
      gSP.changed |= CHANGED_TEXTURE;
}

/* A texture rectangle's coordinates along one of them: @_step to the RDP's
 * pixel, @_len of them, @_scale of the GPU's to one */
static void texrect_coords(float _ul, float _step, float _len, float _scale,
      float _shift, float _tile, bool _point, float *_first, float *_last)
{
   const float c = _ul * _shift - _tile;

   _step  *= _shift;
   *_first = _point ? rdp_texrect_start(c, _step, _scale) : rdp_texrect_start_filtered(c, _step, _scale);
   *_last  = *_first + _step * _len;
}

/* the floats of a vertex, x to t */
#define VERTEX_FLOATS (offsetof(struct SPVertex, HWLight) / sizeof(float))

/* The triangle last added, cut as the RSP cuts it: the shade is taken along
 * the screen, and a vertex behind the eye is nowhere on it */
static void cut_triangle(void)
{
   float corners[RSP_CLIP_CORNERS][VERTEX_FLOATS];
   const struct SPVertex *first;
   const float *in[3];
   int i, k, n, at = VERTBUFF_SIZE + OGL.triangles.corners;

   OGL.triangles.num -= 3;
   for (i = 0; i < 3; i++)
      in[i] = &OGL.triangles.vertices[OGL.triangles.elements[OGL.triangles.num + i]].x;
   first = &OGL.triangles.vertices[OGL.triangles.elements[OGL.triangles.num]];
   n     = (int)rsp_clip_triangle(in, VERTEX_FLOATS, (float)OGL.triangles.clipRatio, OGL.triangles.noNear, corners[0]);

   for (i = 0; i < n; i++)
   {
      struct SPVertex *vtx = &OGL.triangles.vertices[at + i];
      *vtx = *first;
      memcpy(vtx, corners[i], sizeof(corners[i]));
   }
   OGL.triangles.corners += n;
   for (i = 1; i + 1 < n; i++)
      for (k = 0; k < 3; k++)
         OGL.triangles.elements[OGL.triangles.num++] = (GLushort)(at + (k ? i + k - 1 : 0));
}

void OGL_AddTriangle(int v0, int v1, int v2)
{
   uint32_t i;
   const uint32_t outside = OGL.triangles.vertices[v0].clip | OGL.triangles.vertices[v1].clip | OGL.triangles.vertices[v2].clip;
   struct SPVertex *vtx = NULL;

   /* the last flat triangle's vertices can be this one's too */
   if (!(gSP.geometryMode & G_SHADING_SMOOTH) && OGL.triangles.num)
      OGL_DrawTriangles();
   /* room for it cut */
   if (OGL.triangles.num + 3 * (RSP_CLIP_CORNERS - 2) > ELEMBUFF_SIZE ||
         OGL.triangles.corners + RSP_CLIP_CORNERS > CORNERBUFF_SIZE)
      OGL_DrawTriangles();

   OGL.triangles.elements[OGL.triangles.num++] = v0;
   OGL.triangles.elements[OGL.triangles.num++] = v1;
   OGL.triangles.elements[OGL.triangles.num++] = v2;

	if ((gSP.geometryMode & G_SHADE) == 0)
   {
      /* Prim shading, or the vertex's own where it is smooth. No fog but the
       * mode's: the blender would take the alpha of either for one. */
      const bool smooth = (gSP.geometryMode & G_SHADING_SMOOTH) != 0;
      const bool fogged = (gSP.geometryMode & G_FOG) != 0;
      const bool none   = !fogged && Combiner_Fogs();
      for (i = OGL.triangles.num - 3; i < OGL.triangles.num; ++i)
      {
         vtx = (struct SPVertex*)&OGL.triangles.vertices[OGL.triangles.elements[i]];
         vtx->flat_r = smooth ? vtx->r : gDP.primColor.r;
         vtx->flat_g = smooth ? vtx->g : gDP.primColor.g;
         vtx->flat_b = smooth ? vtx->b : gDP.primColor.b;
         vtx->flat_a = none ? 0.0f : smooth || fogged ? vtx->a : gDP.primColor.a;
      }
   }
   else if ((gSP.geometryMode & G_SHADING_SMOOTH) == 0)
   {
      /* Flat shading, by the vertex Fast3D's command names, the first
       * otherwise. The alpha is each vertex's, as the RSP has it. */
      const uint32_t from = __RSP.cmd == 0xBF ? (__RSP.w1 >> 24 & 3) % 3 : 0;
      struct SPVertex *vtx0 = (struct SPVertex*)&OGL.triangles.vertices[from == 0 ? v0 : from == 1 ? v1 : v2];

      for (i = OGL.triangles.num - 3; i < OGL.triangles.num; ++i)
      {
         vtx = (struct SPVertex*)&OGL.triangles.vertices[OGL.triangles.elements[i]];
         vtx->flat_r = vtx0->r;
         vtx->flat_g = vtx0->g;
         vtx->flat_b = vtx0->b;
         vtx->flat_a = vtx->a;
      }
   }

   if (outside & CLIP_OUTSIDE)
      cut_triangle();
}

void OGL_AddTriangleST(const int v[3], const float st[3][2])
{
   int i, at;

   /* room for the three and for them cut, so that adding it draws nothing */
   if (OGL.triangles.num && (!(gSP.geometryMode & G_SHADING_SMOOTH) ||
            OGL.triangles.num + 3 * (RSP_CLIP_CORNERS - 2) > ELEMBUFF_SIZE ||
            OGL.triangles.corners + 3 + RSP_CLIP_CORNERS > CORNERBUFF_SIZE))
      OGL_DrawTriangles();

   at = VERTBUFF_SIZE + OGL.triangles.corners;
   OGL.triangles.corners += 3;
   for (i = 0; i < 3; i++)
   {
      OGL.triangles.vertices[at + i]   = OGL.triangles.vertices[v[i]];
      OGL.triangles.vertices[at + i].s = st[i][0];
      OGL.triangles.vertices[at + i].t = st[i][1];
   }
   OGL_AddTriangle(at, at + 1, at + 2);
}

/* @n elements drawn, at the primitive's depth where that is the source. The
 * vertices have their own again after: another triangle can have them, and a
 * branch goes by it. */
static void draw_elements(GLenum mode, int n, const GLushort *elements)
{
   static float kept[ELEMBUFF_SIZE];
   struct SPVertex *vertices = OGL.triangles.vertices;
   const bool prim = gDP.otherMode.depthSource == G_ZS_PRIM;
   int i;

   if (prim)
   {
      const float z = gln64_prim_depth();
      /* (each can be there more than once) */
      for (i = 0; i < n; i++)
         kept[i] = vertices[elements[i]].z;
      for (i = 0; i < n; i++)
         vertices[elements[i]].z = z * vertices[elements[i]].w;
   }
   GLN_DrawElements(mode, n, GL_UNSIGNED_SHORT, elements);
   if (prim)
      for (i = 0; i < n; i++)
         vertices[elements[i]].z = kept[i];
}

void OGL_DrawTriangles(void)
{
   if (OGL.triangles.num == 0)
      return;

   OGL_prepareDrawTriangle(false);

   draw_elements(GL_TRIANGLES, OGL.triangles.num, OGL.triangles.elements);
   OGL.triangles.num = 0;
   OGL.triangles.corners = 0;
}

void OGL_DrawLine(int v0, int v1, float width )
{
   unsigned short elem[2];

   if (gSP.changed || gDP.changed)
      _updateStates();

   if (OGL.renderState != RS_LINE || scProgramChanged)
   {
      OGL_SetColorArray();
      GLN_DisableVertexAttribArray(SC_TEXCOORD0);
      GLN_DisableVertexAttribArray(SC_TEXCOORD1);
      GLN_VertexAttribPointer(SC_POSITION, 4, GL_FLOAT, GL_FALSE, sizeof(struct SPVertex), &OGL.triangles.vertices[0].x);
      GLN_VertexAttribPointer(SC_COLOR, 4, GL_FLOAT, GL_FALSE, sizeof(struct SPVertex), &OGL.triangles.vertices[0].r);

      SC_ForceUniform1f(uRenderState, RS_LINE);
      _updateCullFace();
      _updateViewport();
      OGL.renderState = RS_LINE;
   }

   elem[0] = v0;
   elem[1] = v1;
   GLN_LineWidth( width * OGL.scaleX );
   draw_elements(GL_LINES, 2, elem);
}

void OGL_DrawRect( int ulx, int uly, int lrx, int lry, float *color)
{
   struct FrameBuffer *pCurrentBuffer;
   float scaleX, scaleY, Z, W;
   bool updateArrays;

   gSP.changed &= ~CHANGED_GEOMETRYMODE; // Don't update cull mode
   if (gSP.changed || gDP.changed)
      _updateStates();

   updateArrays = OGL.renderState != RS_RECT;

   if (updateArrays || scProgramChanged)
   {
      GLN_DisableVertexAttribArray(SC_COLOR);
      GLN_DisableVertexAttribArray(SC_TEXCOORD0);
      GLN_DisableVertexAttribArray(SC_TEXCOORD1);
      SC_ForceUniform1f(uRenderState, RS_RECT);
   }

   if (updateArrays)
   {
      GLN_VertexAttribPointer(SC_POSITION, 4, GL_FLOAT, GL_FALSE, sizeof(GLVertex), &OGL.rect[0].x);
      OGL.renderState = RS_RECT;
   }

   pCurrentBuffer = FrameBuffer_GetCurrent();
   if (pCurrentBuffer == NULL)
      GLN_Viewport(0, OGL_GetHeightOffset(), OGL_GetScreenWidth(), OGL_GetScreenHeight());
   else
      GLN_Viewport(0, 0, gln64_pixels(pCurrentBuffer->m_width, pCurrentBuffer->m_scaleX),
				gln64_pixels(pCurrentBuffer->m_height, pCurrentBuffer->m_scaleY));

   GLN_Disable(CULL_FACE);

   scaleX = pCurrentBuffer != NULL ? 1.0f / pCurrentBuffer->m_width  : gln64VI.rwidth;
   scaleY = pCurrentBuffer != NULL ? 1.0f / pCurrentBuffer->m_height : gln64VI.rheight;
	Z      = gln64_rect_depth();
	W      = 1.0f;

   OGL.rect[0].x = (float)ulx * (2.0f * scaleX) - 1.0f;
   OGL.rect[0].y = (float)uly * (-2.0f * scaleY) + 1.0f;
   OGL.rect[0].z = Z;
   OGL.rect[0].w = W;

   OGL.rect[1].x = (float)lrx * (2.0f * scaleX) - 1.0f;
   OGL.rect[1].y = OGL.rect[0].y;
   OGL.rect[1].z = Z;
   OGL.rect[1].w = W;

   OGL.rect[2].x = OGL.rect[0].x;
   OGL.rect[2].y = (float)lry * (-2.0f * scaleY) + 1.0f;
   OGL.rect[2].z = Z;
   OGL.rect[2].w = W;

   OGL.rect[3].x = OGL.rect[1].x;
   OGL.rect[3].y = OGL.rect[2].y;
   OGL.rect[3].z = Z;
   OGL.rect[3].w = W;

#if 0
	if (ogl.isAdjustScreen() && (gDP.colorImage.width > gln64VI.width * 98 / 100) && (_lrx - _ulx < gln64VI.width * 9 / 10)) {
		const float scale = ogl.getAdjustScale();
		for (uint32_t i = 0; i < 4; ++i)
			m_rect[i].x *= scale;
	}
#endif

	if (gDP.otherMode.cycleType == G_CYC_FILL)
		GLN_VertexAttrib4fv(SC_COLOR, color);
   else
		GLN_VertexAttrib4f(SC_COLOR, 0.0f, 0.0f, 0.0f, 0.0f);

   GLN_DrawArrays(GL_TRIANGLE_STRIP, 0, 4);

	gSP.changed |= CHANGED_GEOMETRYMODE | CHANGED_VIEWPORT;
}

static
bool texturedRectShadowMap(const struct TexturedRectParams *a)
{
	struct FrameBuffer *pCurrentBuffer = FrameBuffer_GetCurrent();
	if (pCurrentBuffer != NULL)
   {
      if (gDP.textureImage.size == 2 && gDP.textureImage.address >= gDP.depthImageAddress &&  gDP.textureImage.address < (gDP.depthImageAddress + gDP.colorImage.width*gDP.colorImage.width * 6 / 4))
      {
#ifdef NEW
         pCurrentBuffer->m_pDepthBuffer->activateDepthBufferTexture(pCurrentBuffer);
         SetDepthFogCombiner();
#endif
      }
   }
	return false;
}

static
bool texturedRectDepthBufferCopy(const struct TexturedRectParams *_params)
{
	// Copy one line from depth buffer into auxiliary color buffer with height = 1.
	// Data from depth buffer loaded into TMEM and then rendered to RDRAM by texrect.
	// Works only with depth buffer emulation enabled.
	// Load of arbitrary data to that area causes weird camera rotation in CBFD.
	const struct gDPTile *pTile = (const struct gDPTile*)gSP.textureTile[0];
	if (pTile->loadType == LOADTYPE_BLOCK && gDP.textureImage.size == 2
         && gDP.textureImage.address >= gDP.depthImageAddress
         &&  gDP.textureImage.address < (gDP.depthImageAddress + gDP.colorImage.width*gDP.colorImage.width * 6 / 4))
   {
      uint32_t x;
	  uint32_t width, ulx;
	  uint16_t *pSrc, *pDst;
      struct FrameBuffer *pBuffer = FrameBuffer_GetCurrent();
      if (config.frameBufferEmulation.enable == 0 || !pBuffer)
         return true;
      /* TODO/FIXMES */
#ifdef NEW
      pBuffer->m_cleared = true;
#endif
      if (config.frameBufferEmulation.copyDepthToRDRAM == 0)
         return true;
#ifdef NEW
      if (FrameBuffer_CopyDepthBuffer(gDP.colorImage.address))
         RDP_RepeatLastLoadBlock();
#endif


      width = (uint32_t)(_params->lrx - _params->ulx);
      ulx = (uint32_t)_params->ulx;
      pSrc = ((uint16_t*)TMEM) + (uint32_t)floorf(_params->uls + 0.5f);
      pDst = (uint16_t*)(gfx_info.RDRAM + gDP.colorImage.address);
      for (x = 0; x < width; ++x)
         pDst[(ulx + x) ^ 1] = swapword(pSrc[x]);

      return true;
   }
	return false;
}

static
bool texturedRectCopyToItself(const struct TexturedRectParams * _params)
{
   struct FrameBuffer *pCurrent = FrameBuffer_GetCurrent();
	if (gSP.textureTile[0]->frameBuffer == pCurrent)
		return true;
	return texturedRectDepthBufferCopy(_params);
}

static bool texturedRectBGCopy(const struct TexturedRectParams *_params)
{
   uint8_t *texaddr, *fbaddr;
   uint32_t y, width, tex_width, uly, lry;
   float flry;
	if (GBI_GetCurrentMicrocodeType() != S2DEX)
		return false;

	flry = _params->lry;
	if (flry > gDP.scissor.lry)
		flry = gDP.scissor.lry;

	width = (uint32_t)(_params->lrx - _params->ulx);
	tex_width = gSP.textureTile[0]->line << 3;
	uly = (uint32_t)_params->uly;
	lry = flry;

	texaddr = gfx_info.RDRAM + gDP.loadInfo[gSP.textureTile[0]->tmem].texAddress + tex_width*(uint32_t)_params->ult + (uint32_t)_params->uls;
	fbaddr = gfx_info.RDRAM + gDP.colorImage.address + (uint32_t)_params->ulx;

	for (y = uly; y < lry; ++y)
   {
		uint8_t *src = texaddr + (y - uly) * tex_width;
		uint8_t *dst = fbaddr + y * gDP.colorImage.width;
		memcpy(dst, src, width);
	}
	FrameBuffer_RemoveBuffer(gDP.colorImage.address);
	return true;
}

static bool texturedRectPaletteMod(const struct TexturedRectParams *_params)
{
   uint32_t i;
   uint16_t env16, prim16, *src, *dst;
   uint8_t envr, envg, envb, prmr, prmg, prmb;
	if (gDP.scissor.lrx != 16 || gDP.scissor.lry != 1 || _params->lrx != 16 || _params->lry != 1)
		return false;
	envr = (uint8_t)(gDP.envColor.r * 31.0f);
	envg = (uint8_t)(gDP.envColor.g * 31.0f);
	envb = (uint8_t)(gDP.envColor.b * 31.0f);
	env16 = (uint16_t)((envr << 11) | (envg << 6) | (envb << 1) | 1);
	prmr = (uint8_t)(gDP.primColor.r * 31.0f);
	prmg = (uint8_t)(gDP.primColor.g * 31.0f);
	prmb = (uint8_t)(gDP.primColor.b * 31.0f);
	prim16 = (uint16_t)((prmr << 11) | (prmg << 6) | (prmb << 1) | 1);
	src = (uint16_t*)&TMEM[256];
	dst = (uint16_t*)(gfx_info.RDRAM + gDP.colorImage.address);
	for (i = 0; i < 16; ++i)
		dst[i ^ 1] = (src[i<<2] & 0x100) ? prim16 : env16;
	return true;
}

static
bool texturedRectMonochromeBackground(const struct TexturedRectParams * _params)
{
	if (gDP.textureImage.address >= gDP.colorImage.address && gDP.textureImage.address <= (gDP.colorImage.address + gDP.colorImage.width*gDP.colorImage.height * 2)) {
#ifdef GL_IMAGE_TEXTURES_SUPPORT
		FrameBuffer * pCurrentBuffer = frameBufferList().getCurrent();
		if (pCurrentBuffer != NULL) {
			FrameBuffer_ActivateBufferTexture(0, pCurrentBuffer);
			SetMonochromeCombiner();
			return false;
		} else
#endif
			return true;
	}
	return false;
}

// Special processing of textured rect.
// Return true if actuial rendering is not necessary
bool(*texturedRectSpecial)(const struct TexturedRectParams * _params) = NULL;

/* From @first to @last, one way or the other, in a texture that wraps at
 * @size: moved to its first image if it starts with one */
static void texrect_first_wrap(float *first, float *last, float size)
{
   if (*last >= *first && fmodf(*first, size) == 0.0f)
   {
      *last -= *first;
      *first = 0.0f;
   }
}

/* all of it is in the texture's first image: beyond that is nothing to filter */
static bool texrect_within(float first, float last, float size)
{
   return MIN(first, last) >= 0.0f && MAX(first, last) <= size;
}

void OGL_DrawTexturedRect(const struct TexturedRectParams *_params)
{
   struct FrameBuffer *pCurrentBuffer;
   float scaleX, scaleY, Z, W;
   float resS, resT, lenS, lenT;
   bool updateArrays, point;

   if (gSP.changed || gDP.changed)
      _updateStates();

   updateArrays = OGL.renderState != RS_TEXTUREDRECT;
   if (updateArrays || scProgramChanged)
   {
      OGL.renderState = RS_TEXTUREDRECT;
      GLN_DisableVertexAttribArray(SC_COLOR);
      OGL_SetTexCoordArrays();
      SC_ForceUniform1f(uRenderState, RS_TEXTUREDRECT);
   }

   if (updateArrays)
   {
      GLN_VertexAttrib4f(SC_COLOR, 0, 0, 0, 0);
      GLN_VertexAttribPointer(SC_POSITION, 4, GL_FLOAT, GL_FALSE, sizeof(GLVertex), &OGL.rect[0].x);
      GLN_VertexAttribPointer(SC_TEXCOORD0, 2, GL_FLOAT, GL_FALSE, sizeof(GLVertex), &OGL.rect[0].s0);
      GLN_VertexAttribPointer(SC_TEXCOORD1, 2, GL_FLOAT, GL_FALSE, sizeof(GLVertex), &OGL.rect[0].s1);
   }

	if (__RSP.cmd == 0xE4 && texturedRectSpecial != NULL && texturedRectSpecial(_params))
   {
      gSP.changed |= CHANGED_GEOMETRYMODE;
      return;
   }

   pCurrentBuffer = FrameBuffer_GetCurrent();

   if (pCurrentBuffer == NULL)
      GLN_Viewport(0, OGL_GetHeightOffset(), OGL_GetScreenWidth(), OGL_GetScreenHeight());
   else
      GLN_Viewport(0, 0, gln64_pixels(pCurrentBuffer->m_width, pCurrentBuffer->m_scaleX),
				gln64_pixels(pCurrentBuffer->m_height, pCurrentBuffer->m_scaleY));

   GLN_Disable(CULL_FACE);

   scaleX = pCurrentBuffer != NULL ? 1.0f / pCurrentBuffer->m_width  : gln64VI.rwidth;
   scaleY = pCurrentBuffer != NULL ? 1.0f / pCurrentBuffer->m_height : gln64VI.rheight;
	Z = gln64_rect_depth();
	W = 1.0f;

   OGL.rect[0].x = (float) _params->ulx * (2.0f * scaleX) - 1.0f;
   OGL.rect[0].y = (float) _params->uly * (-2.0f * scaleY) + 1.0f;
   OGL.rect[0].z = Z;
   OGL.rect[0].w = W;

   OGL.rect[1].x = (float) (_params->lrx) * (2.0f * scaleX) - 1.0f;
   OGL.rect[1].y = OGL.rect[0].y;
   OGL.rect[1].z = Z;
   OGL.rect[1].w = W;

   OGL.rect[2].x = OGL.rect[0].x;
   OGL.rect[2].y = (float) (_params->lry) * (-2.0f * scaleY) + 1.0f;
   OGL.rect[2].z = Z;
   OGL.rect[2].w = W;

   OGL.rect[3].x = OGL.rect[1].x;
   OGL.rect[3].y = OGL.rect[2].y;
   OGL.rect[3].z = Z;
   OGL.rect[3].w = W;

   /* the GPU's pixels to one of the RDP's, and the RDP's pixels along S and T */
   resS  = pCurrentBuffer != NULL ? pCurrentBuffer->m_scaleX : OGL_GetScreenWidth() * gln64VI.rwidth;
   resT  = pCurrentBuffer != NULL ? pCurrentBuffer->m_scaleY : OGL_GetScreenHeight() * gln64VI.rheight;
   lenS  = _params->lrx - _params->ulx;
   lenT  = _params->lry - _params->uly;
   if (_params->flip)
   {
      const float res = resS, len = lenS;
      resS = resT; resT = res;
      lenS = lenT; lenT = len;
   }
   point = TextureCache_PointSampled();

   if (scProgramCurrent->usesT0 && cache.current[0] && gSP.textureTile[0])
   {
      texrect_coords(_params->uls, _params->dsdx, lenS, resS, cache.current[0]->shiftScaleS,
            gSP.textureTile[0]->fuls, point, &OGL.rect[0].s0, &OGL.rect[3].s0);
      texrect_coords(_params->ult, _params->dtdy, lenT, resT, cache.current[0]->shiftScaleT,
            gSP.textureTile[0]->fult, point, &OGL.rect[0].t0, &OGL.rect[3].t0);

      if (cache.current[0]->maskS && !cache.current[0]->mirrorS)
         texrect_first_wrap(&OGL.rect[0].s0, &OGL.rect[3].s0, cache.current[0]->width);
      if (cache.current[0]->maskT && !cache.current[0]->mirrorT)
         texrect_first_wrap(&OGL.rect[0].t0, &OGL.rect[3].t0, cache.current[0]->height);

      GLN_ActiveTexture( GL_TEXTURE0);

      if (texrect_within(OGL.rect[0].s0, OGL.rect[3].s0, cache.current[0]->width))
         TextureCache_SetParam(cache.current[0], TEX_PARAM_WRAP_S, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);

      if (texrect_within(OGL.rect[0].t0, OGL.rect[3].t0, cache.current[0]->height))
         TextureCache_SetParam(cache.current[0], TEX_PARAM_WRAP_T, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

      OGL.rect[0].s0 *= cache.current[0]->scaleS;
      OGL.rect[0].t0 *= cache.current[0]->scaleT;
      OGL.rect[3].s0 *= cache.current[0]->scaleS;
      OGL.rect[3].t0 *= cache.current[0]->scaleT;
   }

   if (scProgramCurrent->usesT1 && cache.current[1] && gSP.textureTile[1])
   {
      texrect_coords(_params->uls, _params->dsdx, lenS, resS, cache.current[1]->shiftScaleS,
            gSP.textureTile[1]->fuls, point, &OGL.rect[0].s1, &OGL.rect[3].s1);
      texrect_coords(_params->ult, _params->dtdy, lenT, resT, cache.current[1]->shiftScaleT,
            gSP.textureTile[1]->fult, point, &OGL.rect[0].t1, &OGL.rect[3].t1);

      if (cache.current[1]->maskS && !cache.current[1]->mirrorS)
         texrect_first_wrap(&OGL.rect[0].s1, &OGL.rect[3].s1, cache.current[1]->width);
      if (cache.current[1]->maskT && !cache.current[1]->mirrorT)
         texrect_first_wrap(&OGL.rect[0].t1, &OGL.rect[3].t1, cache.current[1]->height);

      GLN_ActiveTexture( GL_TEXTURE1);
      if (texrect_within(OGL.rect[0].s1, OGL.rect[3].s1, cache.current[1]->width))
         TextureCache_SetParam(cache.current[1], TEX_PARAM_WRAP_S, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);

      if (texrect_within(OGL.rect[0].t1, OGL.rect[3].t1, cache.current[1]->height))
         TextureCache_SetParam(cache.current[1], TEX_PARAM_WRAP_T, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

      OGL.rect[0].s1 *= cache.current[1]->scaleS;
      OGL.rect[0].t1 *= cache.current[1]->scaleT;
      OGL.rect[3].s1 *= cache.current[1]->scaleS;
      OGL.rect[3].t1 *= cache.current[1]->scaleT;
   }

   if (gDP.otherMode.cycleType == G_CYC_COPY)
   {
      GLN_ActiveTexture(GL_TEXTURE0);
      if (cache.current[0])
      {
         TextureCache_SetParam(cache.current[0], TEX_PARAM_MIN, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
         TextureCache_SetParam(cache.current[0], TEX_PARAM_MAG, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      }
      else
      {
         GLN_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
         GLN_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
      }
   }

   if (_params->flip)
   {
      OGL.rect[1].s0 = OGL.rect[0].s0;
      OGL.rect[1].t0 = OGL.rect[3].t0;
      OGL.rect[1].s1 = OGL.rect[0].s1;
      OGL.rect[1].t1 = OGL.rect[3].t1;

      OGL.rect[2].s0 = OGL.rect[3].s0;
      OGL.rect[2].t0 = OGL.rect[0].t0;
      OGL.rect[2].s1 = OGL.rect[3].s1;
      OGL.rect[2].t1 = OGL.rect[0].t1;
   }
   else
   {
      OGL.rect[1].s0 = OGL.rect[3].s0;
      OGL.rect[1].t0 = OGL.rect[0].t0;
      OGL.rect[1].s1 = OGL.rect[3].s1;
      OGL.rect[1].t1 = OGL.rect[0].t1;

      OGL.rect[2].s0 = OGL.rect[0].s0;
      OGL.rect[2].t0 = OGL.rect[3].t0;
      OGL.rect[2].s1 = OGL.rect[0].s1;
      OGL.rect[2].t1 = OGL.rect[3].t1;
   }

#ifdef NEW
	if (ogl.isAdjustScreen() && (gDP.colorImage.width > gln64VI.width * 98 / 100) && (_params.lrx - _params.ulx < gln64VI.width * 9 / 10))
   {
		const float scale = ogl.getAdjustScale();
		for (uint32_t i = 0; i < 4; ++i)
			m_rect[i].x *= scale;
	}
#endif

   GLN_DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	gSP.changed |= CHANGED_GEOMETRYMODE | CHANGED_VIEWPORT;
}

void OGL_ClearDepthBuffer(bool _fullsize)
{
	if (config.frameBufferEmulation.enable && FrameBuffer_GetCurrent() == NULL)
		return;

#ifdef NEW
	depthBufferList().clearBuffer(_uly, _lry);
#endif

   GLN_Disable(SCISSOR_TEST);
   GLN_DepthMask( GL_TRUE );
   GLN_Clear( GL_DEPTH_BUFFER_BIT );

   _updateDepthUpdate();

   GLN_Enable(SCISSOR_TEST);
}

void OGL_ClearColorBuffer(float *color)
{
	GLN_Disable(SCISSOR_TEST);

   GLN_ClearColor( color[0], color[1], color[2], color[3] );
   GLN_Clear( GL_COLOR_BUFFER_BIT );

	GLN_Enable(SCISSOR_TEST);
}

int OGL_CheckError(void)
{
   GLenum e = glGetError();
   if (e != GL_NO_ERROR)
   {
      printf("GL Error: ");
      switch(e)
      {
         case GL_INVALID_ENUM:   printf("INVALID ENUM"); break;
         case GL_INVALID_VALUE:  printf("INVALID VALUE"); break;
         case GL_INVALID_OPERATION:  printf("INVALID OPERATION"); break;
         case GL_OUT_OF_MEMORY:  printf("OUT OF MEMORY"); break;
      }
      printf("\n");
      return 1;
   }
   return 0;
}

void OGL_SwapBuffers(void)
{
   int retro_return(bool a);
   // if emulator defined a render callback function, call it before
   // buffer swap
   if (renderCallback)
      (*renderCallback)();
   /* on Vulkan the frame to the window, where it is presented from */
   if (GLN64_ON_VK)
      gln64_vk_swap();
   retro_return(true);

   scProgramChanged = 0;
	gDP.otherMode.l = 0;
	gln64gDPSetTextureLUT(G_TT_NONE);
	++__RSP.DList;
}

void _setSpecialTexrect(void)
{
	const char * name = __RSP.romname;
	if (strstr(name, (const char *)"Beetle") || strstr(name, (const char *)"BEETLE") || strstr(name, (const char *)"HSV")
		|| strstr(name, (const char *)"DUCK DODGERS") || strstr(name, (const char *)"DAFFY DUCK"))
		texturedRectSpecial = texturedRectShadowMap;
	else if (strstr(name, (const char *)"Perfect Dark") || strstr(name, (const char *)"PERFECT DARK"))
		texturedRectSpecial = texturedRectDepthBufferCopy; // See comments to that function!
	else if (strstr(name, (const char *)"CONKER BFD"))
		texturedRectSpecial = texturedRectCopyToItself;
	else if (strstr(name, (const char *)"YOSHI STORY"))
		texturedRectSpecial = texturedRectBGCopy;
	else if (strstr(name, (const char *)"PAPER MARIO") || strstr(name, (const char *)"MARIO STORY"))
		texturedRectSpecial = texturedRectPaletteMod;
	else if (strstr(name, (const char *)"ZELDA"))
		texturedRectSpecial = texturedRectMonochromeBackground;
	else
		texturedRectSpecial = NULL;
}

bool OGL_Start(void)
{
   float f;
   /* on Vulkan the state below goes to the renderer, made here */
   gln64_vk_open();
   _initStates();
	_setSpecialTexrect();

   //check extensions
   if ((config.texture.maxAnisotropy>0) && !GLN64_ON_VK && !OGL_IsExtSupported("GL_EXT_texture_filter_anistropic"))
   {
      LOG(LOG_WARNING, "Anistropic Filtering is not supported.\n");
      config.texture.maxAnisotropy = 0;
   }

   f = 0;
   if (GLN64_ON_VK)
      f = gln64_vk_max_anisotropy();
   else
      glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &f);
   if (config.texture.maxAnisotropy > ((int)f))
   {
      LOG(LOG_WARNING, "Clamping max anistropy to %ix.\n", (int)f);
      config.texture.maxAnisotropy = (int)f;
   }

   //Print some info
   LOG(LOG_VERBOSE, "[gles2n64]: Enable Runfast... \n");

   //We must have a shader bound before binding any textures:
   Combiner_Init();
   Combiner_Set(EncodeCombineMode(0, 0, 0, TEXEL0, 0, 0, 0, TEXEL0, 0, 0, 0, TEXEL0, 0, 0, 0, TEXEL0), -1);
   Combiner_Set(EncodeCombineMode(0, 0, 0, SHADE, 0, 0, 0, 1, 0, 0, 0, SHADE, 0, 0, 0, 1), -1);

   TextureCache_Init();

   OGL.renderState = RS_NONE;
   gSP.changed = gDP.changed = 0xFFFFFFFF;

   memset(OGL.triangles.vertices, 0, sizeof(OGL.triangles.vertices));
   memset(OGL.triangles.elements, 0, sizeof(OGL.triangles.elements));

   OGL.triangles.num = 0;
   OGL.triangles.corners = 0;
   OGL.triangles.clipRatio = 1;
   OGL.triangles.noNear = 0;
   OGL.triangles.branchByW = 0;

   return true;
}
