#include <string.h>
/*
Copyright (C) 2003 Rice1964

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

#include <encodings/crc32.h>
#include <math.h>
#include <time.h>

#include "../../libretro/libretro_private.h"
#include "../../Graphics/RDP/gDP_funcs_prot.h"
#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/RDP/RDP_state.h"
#include "../../Graphics/RDP/rdp_triangle.h"
#include "../../Graphics/RDP/rdp_yuv.h"
#include "../../Graphics/RSP/RSP_state.h"
#include "../../Graphics/RSP/rsp_othermode.h"
#include "../../Graphics/RSP/rsp_s2dex.h"
#include "../../Graphics/rdp_coverage.h"

#include "ConvertImage.h"
#include "GraphicsContext.h"
#include "Render.h"
#include "RenderTexture.h"
#include "Video.h"
#include "ucode.h"
#include "../../Graphics/RSP/rsp_branch.h"
#include "../../Graphics/RSP/rsp_clip.h"


#ifdef _MSC_VER
#define strncasecmp _strnicmp
#else
#include <strings.h>
#endif




/*                    uCode Config */


#define MAX_UCODE_INFO  16
UcodeInfo ucodeInfo[MAX_UCODE_INFO];

RDPInstruction LoadedUcodeMap[256];
char* LoadedUcodeNameMap[256];

OSTask *g_pOSTask = NULL;
UcodeInfo lastUcodeInfo;
/* the ucode DLParser_CheckUcode last found is a line one, L3DEX or L3DEX2 */
static bool ucodeCheckedLines;
/* and is one of these (RSP_Turbo3D.h), which go for ucode 0, or none */
enum { UCODE_IS_TURBO3D = 1, UCODE_IS_T3DUX };
static int ucodeTurbo3D;
static int RSP_WhichTurbo3D(uint32_t ucStart, uint32_t ucDStart);
UcodeInfo UsedUcodes[MAX_UCODE_INFO];
const uint32_t maxUsedUcodes = sizeof(UsedUcodes)/sizeof(UcodeInfo);



/*                     Ucodes */



UcodeMap *ucodeMaps[] = 
{
    &ucodeMap0,             /* ucode 0 - Mario */
    &ucodeMap1,             /* ucode 1 - GBI1 */
    NULL,                   /* ucode 2 - Golden Eye */
    &ucodeMap3,             /* ucode 3 - S2DEX GBI2 */
    NULL,                   /* ucode 4 - Wave Racer */
    &ucodeMap5,             /* ucode 5 - BGI2 */
    NULL,                   /* ucode 6 - DKR */
    &ucodeMap7,             /* ucode 7 - S2DEX */
    NULL,                   /* ucode 8 - ucode 0 with sprite2D, for Demo Puzzle Master 64 */
    NULL,                   /* ucode 9 - Perfect Dark */
    NULL,                   /* ucode 10 - Conker */
    NULL,                   /* ucode 11 - Gemini */
    NULL,                   /* ucode 12 - Silicon Valley, Spacestation */
    NULL,                   /* ucode 13 - modified ucode S2DEX */
    NULL,                   /* ucode 14 - OgreBattle Background */
    NULL,                   /* ucode 15 - ucode 0 with sprite2D */
    NULL,                   /* ucode 16 - Star War, Shadow of Empire */
    NULL,                   /* ucode 17 - Star Wars - Rogue Squadron, */
    NULL,                   /* ucode 18 - World Driver Championship */
    NULL,                   /* ucode 19 - Last Legion UX */
    &ucodeMap1,             /* ucode 20 - ZSortp */
};

uint32_t vertexMultVals[] =
{
    10, /* ucode 0 - Mario */
    2,  /* ucode 1 - GBI1 */
    10, /* ucode 2 - Golden Eye */
    2,  /* ucode 3 - S2DEX GBI2 */
    5,  /* ucode 4 - Wave Racer */
    2,  /* ucode 5 - BGI2 */
    10, /* ucode 6 - DKR */
    2,  /* ucode 7 - S2DEX */
    10, /* ucode 8 - ucode 0 with sprite2D, for Demo Puzzle Master 64 */
    10, /* ucode 9 - Perfect Dark */
    2,  /* ucode 10 - Conker */
    10, /* ucode 11 - Gemini */
    2,  /* ucode 12 - Silicon Valley, Spacestation */
    2,  /* ucode 13 - modified ucode S2DEX */
    2,  /* ucode 14 - OgreBattle Background */
    10, /* ucode 15 - ucode 0 with sprite2D */
    5,  /* ucode 16 - Star War, Shadow of Empire */

    2,  /* ucode 17 - Star Wars - Rogue Squadron, */
    2,  /* ucode 18 - World Driver Championship, check me here */
    2,  /* ucode 19 - Last Legion UX, check me here */
    2,  /* ucode 20 - ZSortp */
};

unsigned char gLastMicrocodeString[ 300 ] = "";

/* ***************************************************************************** */

/* ***************************************************************************** */
static UcodeData g_UcodeData[] =
{
    /* crc_size, crc_800; */

    {0, 0x150c3ce8, 0x150c3ce8, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Super Mario 64 */
    {4, 0x2b94276f, 0x2b94276f, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Wave Race 64 (v1.0) */
    {16,0xb1870454, 0xb1870454, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Star Wars - Shadows of the Empire (v1.0), */
    {0, 0x51671ae4, 0x51671ae4, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Pilot Wings 64, */
    {0, 0x67b5ac55, 0x67b5ac55, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Wibble, */
    {0, 0x64dc8104, 0x64dc8104, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Dark Rift, */
    {0, 0x309f363d, 0x309f363d, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Killer Instinct Gold, */
    {0, 0xfcb57e57, 0xfcb57e57, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Blast Corps, */
    {0, 0xb420f35a, 0xb420f35a, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",}, /* Blast Corps, */
    {0, 0x6e26c1df, 0x7c98e9c2, (unsigned char*)"RSP SW Version: 2.0D, 04-01-96",},
    {2, 0xc02ac7bc, 0xc02ac7bc, (unsigned char*)"RSP SW Version: 2.0G, 09-30-96",}, /* GoldenEye 007, */
    {0, 0xe5fee3bc, 0xe5fee3bc, (unsigned char*)"RSP SW Version: 2.0G, 09-30-96",}, /* Aero Fighters Assault, */
    {8, 0xe4bb5ad8, 0x80129845, (unsigned char*)"RSP SW Version: 2.0G, 09-30-96",}, /* Puzzle Master 64, */
    {0, 0x72109ec6, 0x72109ec6, (unsigned char*)"RSP SW Version: 2.0H, 02-12-97",}, /* Duke Nukem 64, */
    {0, 0xf24a9a04, 0xf24a9a04, (unsigned char*)"RSP SW Version: 2.0H, 02-12-97",}, /* Tetrisphere, */
    {15,0x700de42e, 0x700de42e, (unsigned char*)"RSP SW Version: 2.0H, 02-12-97",}, /* Wipeout 64 (uses GBI1 too!), */
    {15,0x1b304a74, 0x1b304a74, (unsigned char*)"RSP SW Version: 2.0H, 02-12-97",}, /* Flying Dragon, */
    {15,0xe4bb5ad8, 0xa7b2f704, (unsigned char*)"RSP SW Version: 2.0H, 02-12-97",}, /* Silicon Valley, */
    {15,0xe4bb5ad8, 0x88202781, (unsigned char*)"RSP SW Version: 2.0H, 02-12-97",}, /* Glover, */
    {0, 0xe466b5bd, 0xe466b5bd, (unsigned char*)"Unknown 0xe466b5bd, 0xe466b5bd",}, /* Dark Rift, */
    {9, 0x7064a163, 0x7064a163, (unsigned char*)"Unknown 0x7064a163, 0x7064a163",}, /* Perfect Dark (v1.0), */
    {0, 0x6522df69, 0x71bd078d, (unsigned char*)"Unknown 0x6522df69, 0x71bd078d",}, /* Tetris */
    {0, 0x6522df69, 0x1b0c23a8, (unsigned char*)"Unknown 0x6522df69, 0x1b0c23a8",}, /* Pachinko Nichi */

    /* GBI1 */

    {1, 0x45ca328e, 0x45ca328e, (unsigned char*)"RSP Gfx ucode F3DLX         0.95 Yoshitaka Yasumoto Nintendo.",},    /* Mario Kart 64, */
    {1, 0x98e3b909, 0x98e3b909, (unsigned char*)"RSP Gfx ucode F3DEX         0.95 Yoshitaka Yasumoto Nintendo.",},    /* Mario Kart 64 */
    {1, 0x5d446090, 0x5d446090, (unsigned char*)"RSP Gfx ucode F3DLP.Rej     0.96 Yoshitaka Yasumoto Nintendo.",}, /* Jikkyou J. League Perfect Striker, */
    {1, 0x244f5ca3, 0x244f5ca3, (unsigned char*)"RSP Gfx ucode F3DEX         1.00 Yoshitaka Yasumoto Nintendo.",},    /* F-1 Pole Position 64, */
    {1, 0x6a022585, 0x6a022585, (unsigned char*)"RSP Gfx ucode F3DEX.NoN     1.00 Yoshitaka Yasumoto Nintendo.",},   /* Turok - The Dinosaur Hunter (v1.0), */
    {1, 0x150706be, 0x150706be, (unsigned char*)"RSP Gfx ucode F3DLX.NoN     1.00 Yoshitaka Yasumoto Nintendo.",},   /* Extreme-G, */
    {1, 0x503f2c53, 0x503f2c53, (unsigned char*)"RSP Gfx ucode F3DEX.NoN     1.21 Yoshitaka Yasumoto Nintendo.",},   /* Bomberman 64, */
    {1, 0xc705c37c, 0xc705c37c, (unsigned char*)"RSP Gfx ucode F3DLX         1.21 Yoshitaka Yasumoto Nintendo.",},    /* Fighting Force 64, Wipeout 64 */
    {1, 0xa2146075, 0xa2146075, (unsigned char*)"RSP Gfx ucode F3DLX.NoN     1.21 Yoshitaka Yasumoto Nintendo.",},   /* San Francisco Rush - Extreme Racing, */
    {1, 0xb65aa2da, 0xb65aa2da, (unsigned char*)"RSP Gfx ucode L3DEX         1.21 Yoshitaka Yasumoto Nintendo.",},    /* Wipeout 64, */
    {1, 0x0c8e5ec9, 0x0c8e5ec9, (unsigned char*)"RSP Gfx ucode F3DEX         1.21 Yoshitaka Yasumoto Nintendo.",},
    {1, 0xe30795f2, 0xa53df3c4, (unsigned char*)"RSP Gfx ucode F3DLP.Rej     1.21 Yoshitaka Yasumoto Nintendo.",},

    {1, 0xaebeda7d, 0xaebeda7d, (unsigned char*)"RSP Gfx ucode F3DLX.Rej     1.21 Yoshitaka Yasumoto Nintendo.",}, /* Jikkyou World Soccer 3, */
    {1, 0x0c8e5ec9, 0x0c8e5ec9, (unsigned char*)"RSP Gfx ucode F3DEX         1.23 Yoshitaka Yasumoto Nintendo" ,},    /* Wave Race 64 (Rev. 2) - Shindou Rumble Edition (JAP) */
    {1, 0xc705c37c, 0xc705c37c, (unsigned char*)"RSP Gfx ucode F3DLX         1.23 Yoshitaka Yasumoto Nintendo.",},    /* GT */
    {1, 0x2a61350d, 0x2a61350d, (unsigned char*)"RSP Gfx ucode F3DLX         1.23 Yoshitaka Yasumoto Nintendo.",},    /* Toy Story2 */
    {1, 0x0c8e5ec9, 0x0c8e5ec9, (unsigned char*)"RSP Gfx ucode F3DEX         1.23 Yoshitaka Yasumoto Nintendo.",},    /* Wave Race 64 Shindou Edition */
    {12,0xfc6529aa, 0xfc6529aa, (unsigned char*)"RSP Gfx ucode F3DEX         1.23 Yoshitaka Yasumoto Nintendo.",},    /* Superman - The Animated Series, */
    {1, 0xa56cf996, 0xa56cf996, (unsigned char*)"RSP Gfx ucode L3DEX         1.23 Yoshitaka Yasumoto Nintendo.",},    /* Flying Dragon, */
    {1, 0xcc83b43f, 0xcc83b43f, (unsigned char*)"RSP Gfx ucode F3DEX.NoN     1.23 Yoshitaka Yasumoto Nintendo.",},   /* AeroGauge, */
    {1, 0xca8927a0, 0xca8927a0, (unsigned char*)"RSP Gfx ucode F3DLX.Rej     1.23 Yoshitaka Yasumoto Nintendo.",}, /* Puzzle Bobble 64, */
    {1, 0x25689c75, 0xbe481ae8, (unsigned char*)"RSP Gfx ucode F3DLP.Rej     1.23 Yoshitaka Yasumoto Nintendo.",},
    {1, 0xd2d747b7, 0xd2d747b7, (unsigned char*)"RSP Gfx ucode F3DLX.NoN     1.23 Yoshitaka Yasumoto Nintendo.",},   /* Penny Racers, */
    {1, 0xa849c858, 0x5bd32b5a, (unsigned char*)"RSP Gfx ucode F3DTEX/A      1.23 Yoshitaka Yasumoto Nintendo.",},    /* Tamagotchi */

    {7, 0xecd8b772, 0xecd8b772, (unsigned char*)"RSP Gfx ucode S2DEX  1.06 Yoshitaka Yasumoto Nintendo.",},           /* Yoshi's Story, */
    {7, 0xf59132f5, 0xf59132f5, (unsigned char*)"RSP Gfx ucode S2DEX  1.07 Yoshitaka Yasumoto Nintendo.",},           /* Bakuretsu Muteki Bangaioh, */
    {7, 0x961dd811, 0x961dd811, (unsigned char*)"RSP Gfx ucode S2DEX  1.03 Yoshitaka Yasumoto Nintendo.",},           /* GT */

    {5, 0x3e083afa, 0x722f97cc, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   fifo 2.03  Yoshitaka Yasumoto 1998 Nintendo.",},    /* F-Zero X, */
    {5, 0xa8050bd1, 0xa8050bd1, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.03  Yoshitaka Yasumoto 1998 Nintendo.",},     /* F-Zero X, */
    {5, 0x4e8055f0, 0x4e8055f0, (unsigned char*)"RSP Gfx ucode F3DLX.Rej   fifo 2.03  Yoshitaka Yasumoto 1998 Nintendo.",},  /* F-Zero X, */
    {5, 0xabf001f5, 0xabf001f5, (unsigned char*)"RSP Gfx ucode F3DFLX.Rej  fifo 2.03F Yoshitaka Yasumoto 1998 Nintendo.",},  /* F-Zero X, */
    {5, 0xadb4b686, 0xadb4b686, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.04  Yoshitaka Yasumoto 1998 Nintendo.",},     /* Top Gear Rally 2, */
    {5, 0x779e2a9b, 0x779e2a9b, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   fifo 2.04  Yoshitaka Yasumoto 1998 Nintendo.",},    /* California Speed, */
    {5, 0xa8cb3e09, 0xa8cb3e09, (unsigned char*)"RSP Gfx ucode L3DEX       fifo 2.04  Yoshitaka Yasumoto 1998 Nintendo.",},     /* In-Fisherman Bass Hunter 64, */
    {5, 0x2a1341d6, 0x2a1341d6, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.04H Yoshitaka Yasumoto 1998 Nintendo.",},     /* Kirby 64 - The Crystal Shards, */
    {5, 0x3e083afa, 0x89a8e0ed, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo.",},    /* Carmageddon 64 (uncensored), */
    {5, 0x4964b75d, 0x4964b75d, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo.",},
    {5, 0x39e3e95a, 0x39e3e95a, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo."},      /* Knife Edge - Nose Gunner, */
    {5, 0xd2913522, 0xd2913522, (unsigned char*)"RSP Gfx ucode F3DAM       fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo."},      /* Hey You, Pikachu!, */
    {5, 0x3e083afa, 0xc998443f, (unsigned char*)"RSP Gfx ucode F3DEX       xbus 2.05  Yoshitaka Yasumoto 1998 Nintendo."},      /* Triple play */
    {5, 0xf4184a7d, 0xf4184a7d, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.06  Yoshitaka Yasumoto 1998 Nintendo.",},     /* Hey You, Pikachu!, */
    {5, 0x595a88de, 0x595a88de, (unsigned char*)"RSP Gfx ucode F3DEX.Rej   fifo 2.06  Yoshitaka Yasumoto 1998 Nintendo.",},  /* Bio Hazard 2, */
    {5, 0x0259f764, 0x0259f764, (unsigned char*)"RSP Gfx ucode F3DLX.Rej   fifo 2.06  Yoshitaka Yasumoto 1998 Nintendo.",},  /* Mario Party, */
    {5, 0xe1a5477a, 0xe1a5477a, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   xbus 2.06  Yoshitaka Yasumoto 1998 Nintendo.",},    /* Command & Conquer, */
    {5, 0x4cfa0a19, 0x4cfa0a19, (unsigned char*)"RSP Gfx ucode F3DZEX.NoN  fifo 2.06H Yoshitaka Yasumoto 1998 Nintendo.",},    /* The Legend of Zelda - Ocarina of Time (v1.0), */
    {5, 0x2cbd9514, 0x5f40b9f5, (unsigned char*)"RSP Gfx ucode F3DZEX.NoN  fifo 2.06H Yoshitaka Yasumoto 1998 Nintendo.",},

    {5, 0x3e083afa, 0x882680f4, (unsigned char*)"RSP Gfx ucode L3DEX       fifo 2.07  Yoshitaka Yasumoto 1998 Nintendo."},      /* Polaris Sno */

    {5, 0xdeb1cac0, 0xdeb1cac0, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   fifo 2.07  Yoshitaka Yasumoto 1998 Nintendo.",},    /* Knockout Kings 2000, */
    {5, 0xf4184a7d, 0xf4184a7d, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.07  Yoshitaka Yasumoto 1998 Nintendo.",},     /* Xena Warrior Princess - Talisman of Fate, Army Men - Air Combat, Destruction Derby */
    {5, 0x4b013e60, 0x4b013e60, (unsigned char*)"RSP Gfx ucode F3DEX       xbus 2.07  Yoshitaka Yasumoto 1998 Nintendo.",},     /* Lode Runner 3-D, */
    {5, 0xd1a63836, 0xd1a63836, (unsigned char*)"RSP Gfx ucode L3DEX       fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},     /* Hey You, Pikachu!, */
    {5, 0x97193667, 0x97193667, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},     /* Top Gear Hyper-Bike, */
    {5, 0x92149ba8, 0x92149ba8, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.08  Yoshitaka Yasumoto/Kawasedo 1999.",},     /* Paper Mario, */
    {5, 0xae0fb88f, 0xae0fb88f, (unsigned char*)"RSP Gfx ucode F3DEX       xbus 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},     /* WWF WrestleMania 2000, */
    {5, 0xc572f368, 0xc572f368, (unsigned char*)"RSP Gfx ucode F3DLX.Rej   xbus 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},     /* WWF No Mercy, */
    {5, 0x3e083afa, 0x74252492, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   xbus 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},

    {5, 0x9c2edb70, 0xea98e740, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},    /* LEGO Racers, */
    {5, 0x79e004a6, 0x79e004a6, (unsigned char*)"RSP Gfx ucode F3DLX.Rej   fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},  /* Mario Party 2, */
    {5, 0xaa6ab3ca, 0xaa6ab3ca, (unsigned char*)"RSP Gfx ucode F3DEX.Rej   fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},  /* V-Rally Edition 99, */
    {5, 0x2c597e0f, 0x2c597e0f, (unsigned char*)"RSP Gfx ucode F3DEX       fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},     /* Cruis'n Exotica, */
    {10, 0x4e5f3e3b, 0x4e5f3e3b,(unsigned char*)"RSP Gfx ucode F3DEXBG.NoN fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},    /* Conker The Bad Fur Day */
    {5, 0x61f31862, 0x61f31862, (unsigned char*)"RSP Gfx ucode F3DEX.NoN   fifo 2.08H Yoshitaka Yasumoto 1999 Nintendo.",},    /* Pokemon Snap, */
    {5, 0x005f5b71, 0x005f5b71, (unsigned char*)"RSP Gfx ucode F3DZEX.NoN  fifo 2.08I Yoshitaka Yasumoto/Kawasedo 1999.",},    /* The Legend of Zelda 2 - Majora's Mask, */

    {3, 0x41839d1e, 0x41839d1e, (unsigned char*)"RSP Gfx ucode S2DEX       fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo.",},     /* Chou Snobow Kids, */
    {3, 0x2cbd9514, 0xc639dbb9, (unsigned char*)"RSP Gfx ucode S2DEX       xbus 2.06  Yoshitaka Yasumoto 1998 Nintendo.",},
    {3, 0xec89e273, 0xec89e273, (unsigned char*)"RSP Gfx ucode S2DEX       fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},     /* V-Rally Edition 99, */
    {3, 0x9429b7d6, 0x9429b7d6, (unsigned char*)"RSP Gfx ucode S2DEX       xbus 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},     /* Star Craft, */
    /* {14,0x5a72397b, 0xec89e273, "RSP Gfx ucode S2DEX       fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},                   OgreBattle Background, */
    {3, 0x2cbd9514, 0xec89e273, (unsigned char*)"RSP Gfx ucode S2DEX       fifo 2.08  Yoshitaka Yasumoto 1999 Nintendo.",},     /* Zelda MM, */

    {6, 0x6aef74f8, 0x6aef74f8, (unsigned char*)"Unknown 0x6aef74f8, 0x6aef74f8",}, /* Diddy Kong Racing (v1.0), */
    {6, 0x4c4eead8, 0x4c4eead8, (unsigned char*)"Unknown 0x4c4eead8, 0x4c4eead8",}, /* Diddy Kong Racing (v1.1), */

    {1, 0xed421e9a, 0xed421e9a, (unsigned char*)"Unknown 0xed421e9a, 0xed421e9a",}, /* Kuiki Uhabi Suigo, */
    {5, 0x37751932, 0x55c0fd25, (unsigned char*)"Unknown 0x37751932, 0x55c0fd25",}, /* Bio Hazard 2, */
    {11,0xbe0b83e7, 0xbe0b83e7,(unsigned char*)"Unknown 0xbe0b83e7, 0xbe0b83e7",},  /* Jet Force Gemini, */

    {17, 0x02e882cf, 0x2ad17281, (unsigned char*)"Unknown 0x02e882cf, 0x2ad17281",}, /* Indiana Jones, */
    {17, 0x1f7d9118, 0xdab2199b, (unsigned char*)"Unknown 0x1f7d9118, 0xdab2199b",}, /* Battle Naboo, */
    {17, 0x74583614, 0x74583614, (unsigned char*)"Unknown 0x74583614, 0x74583614",}, /* Star Wars - Rogue Squadron, */
    {17, 0xe37e2f49, 0x1eb63fd8, (unsigned char*)"Unknown 0xe37e2f49, 0x1eb63fd8",}, /* Star Wars - Rogue Squadron, */
    {17, 0x8ce1af3d, 0xb2760ea2, (unsigned char*)"Unknown 0x8ce1af3d, 0xb2760ea2",}, /* Star Wars - Rogue Squadron, */

    {18, 0x7b685972, 0x57b8095a, (unsigned char*)"Unknown 0x7b685972, 0x57b8095a",}, /* World Driver Championship */
    {18, 0xe92dbb9b, 0x57b8095a, (unsigned char*)"Unknown 0xe92dbb9b, 0x57b8095a",}, /* World Driver Championship */
    {18, 0xe6c9acc1, 0x65f80845, (unsigned char*)"Unknown 0xe6c9acc1, 0x65f80845",}, /* World Driver Championship */
    {18, 0x6522df69, 0x720b88a0, (unsigned char*)"Unknown 0x6522df69, 0x720b88a0",}, /* World Driver Championship */
    {18, 0x6522df69, 0xf1e8ba9e, (unsigned char*)"Unknown 0x6522df69, 0xf1e8ba9e",}, /* World Driver Championship */

    {19, 0xa486bed3, 0xa486bed3, (unsigned char*)"Unknown 0xa486bed3, 0xa486bed3",}, /* Last Legion UX, */
    {19, 0x6b519381, 0xfebacfd8, (unsigned char*)"Unknown in Toukan Road",}, /* I don't know which ucode */

    {20, 0x6d2a01b1, 0x6d2a01b1, (unsigned char*)"RSP Gfx ucode ZSortp 0.33 Yoshitaka Yasumoto Nintendo.",}, /* Mia Hamm Soccer 64, */
};

FiddledVtx * g_pVtxBase=NULL;

/* The microcodes' own copies of the RDP's modes (rsp_othermode.h), Fast3D's and
 * F3DEX 1.x's and F3DEX2's, and whether the microcode is S2DEX or ZSort, which
 * go on from what the RDP has */
static struct rsp_othermode g_ownOtherMode;
static struct rsp_othermode g_ownOtherMode2;
static bool g_otherModeOfRDP;

SetImgInfo g_TI = { G_IM_FMT_RGBA, G_IM_SIZ_16b, 1, 0 };
SetImgInfo g_CI = { G_IM_FMT_RGBA, G_IM_SIZ_16b, 1, 0 };
SetImgInfo g_ZI = { G_IM_FMT_RGBA, G_IM_SIZ_16b, 1, 0 };
RenderTextureInfo g_ZI_saves[2];

TMEMLoadMapInfo g_tmemLoadAddrMap[0x200];   /* Totally 4KB TMEM */
TMEMLoadMapInfo g_tmemInfo0;                /* Info for Tmem=0 */
TMEMLoadMapInfo g_tmemInfo1;                /* Info for Tmem=0x100 */

const char *pszImgSize[4] = {"4", "8", "16", "32"};
const char *textluttype[4] = {"RGB16", "I16?", "RGBA16", "IA16"};
uint16_t  g_wRDPTlut[0x200];
uint32_t  g_dwRDPPalCrc[16];

/* ---- coverage the game reads back (Graphics/rdp_coverage.h) ---- */

static void coverage_clip(int32_t *_ulx, int32_t *_uly, int32_t *_lrx, int32_t *_lry)
{
   if (*_ulx < gRDP.scissor.left)   *_ulx = gRDP.scissor.left;
   if (*_uly < gRDP.scissor.top)    *_uly = gRDP.scissor.top;
   if (*_lrx > gRDP.scissor.right)  *_lrx = gRDP.scissor.right;
   if (*_lry > gRDP.scissor.bottom) *_lry = gRDP.scissor.bottom;
}

/* A fill rectangle in one cycle or two, in a mode that may draw memory
 * coverage (ricegDPFillRect): if it does, the coverage, as full coverage,
 * in RDRAM (Rice's image of it keeps none, and a game can read it) */
RDPCVG_COLD void rice_coverage_fill(int32_t _ulx, int32_t _uly, int32_t _lrx, int32_t _lry)
{
   if (gRDP.otherMode.cycle_type != G_CYC_1CYCLE || !rdpcvg_draws_coverage(gRDP.otherMode._u32[0]))
      return;
   coverage_clip(&_ulx, &_uly, &_lrx, &_lry);
   rdpcvg_fill((uint8_t*)gfx_info.RDRAM, g_dwRamSize, g_CI.dwAddr, g_CI.dwWidth, g_CI.dwSize,
         _ulx, _uly, _lrx, _lry, gRDP.blendColor >> 8);
}

/* A texture rectangle copying a 16-bit tile's texels into an 8-bit image,
 * such as that coverage, writes them in RDRAM too. Rice keeps no TMEM, so
 * the texels are read where the load that filled the tile's TMEM read
 * them, when the tile starts where that load did and has its rows. */
static RDPCVG_COLD void coverage_texrect(uint32_t _w0, uint32_t _w1, uint32_t _w2, uint32_t _w3)
{
   const uint32_t tileno = (_w1 >> 24) & 7;
   const struct gDPTile *tile = &gDP.tiles[tileno];
   const TileAdditionalInfo *tileinfo = &gRDP.tilesinfo[tileno];
   const TMEMLoadMapInfo *load = &g_tmemLoadAddrMap[tile->tmem];
   const double dsdx = (int16_t)(_w3 >> 16) / 1024.0;
   const double dtdy = (int16_t)(_w3 & 0xFFFF) / 1024.0;
   const uint64_t mux = rice_render.mux;
   int32_t ulx = (int32_t)((_w1 >> 14) & 0x3FF), uly = (int32_t)((_w1 >> 2) & 0x3FF);
   int32_t lrx = (int32_t)((_w0 >> 14) & 0x3FF), lry = (int32_t)((_w0 >> 2) & 0x3FF);
   const int32_t ulx0 = ulx, uly0 = uly;
   rdpcvg_rdram_tile src;
   if (!rdpcvg_is_texel_copy(gRDP.otherMode.cycle_type, gRDP.otherMode._u32[0], (uint32_t)(mux >> 32) & 0x1f,
            (uint32_t)(mux >> 6) & 7, g_CI.dwSize, tile->size, tile->format, dsdx, dtdy, 0))
      return;
   if (load->bSetBy != CMD_LOADTILE || load->dwTmem != tile->tmem || load->dwSize != G_IM_SIZ_16b ||
         load->dwLine != tile->line)
      return;
   src.rdram   = (const uint8_t*)gfx_info.RDRAM;
   src.size    = g_dwRamSize;
   src.bpl     = load->dwWidth << 1;
   src.address = load->dwLoadAddress + (uint32_t)load->tl * src.bpl + ((uint32_t)load->sl << 1);
   coverage_clip(&ulx, &uly, &lrx, &lry);
   rdpcvg_texrect_8((uint8_t*)gfx_info.RDRAM, g_dwRamSize, g_CI.dwAddr, g_CI.dwWidth, ulx, uly, lrx, lry,
         ((int16_t)(_w2 >> 16) >> 5) - tileinfo->hilite_sl + (ulx - ulx0),
         ((int16_t)(_w2 & 0xFFFF) >> 5) - tileinfo->hilite_tl + (uly - uly0),
         (uint32_t)(tileinfo->hilite_sh - tileinfo->hilite_sl + 1), (uint32_t)(tileinfo->hilite_th - tileinfo->hilite_tl + 1),
         tile->format == G_IM_FMT_IA, rdpcvg_rdram_texel16, &src);
}

#include "FrameBuffer.h"
#include "RiceImage.h"
#include "RSP_GBI0.h"
#include "RSP_GBI1.h"
#include "RSP_GBI2.h"
#include "RSP_GBI2_ext.h"
#include "RSP_GBI_Others.h"
#include "RSP_GBI_Sprite2D.h"
#include "RDP_Texture.h"



/*                  Init and Reset */



void DLParser_Init()
{
    int i;
    RDP_ResetList();
    status.gRDPTime = 0;
    status.gDlistCount = 0;
    status.gUcodeCount = 0;
    status.frameReadByCPU = false;
    status.SPCycleCount = 0;
    status.DPCycleCount = 0;
    status.bN64IsDrawingTextureBuffer = false;
    status.bDirectWriteIntoRDRAM = false;
    status.bHandleN64RenderTexture = false;

    status.bUcodeIsKnown = false;
    status.lastPurgeTimeTime = status.gRDPTime;

    status.curRenderBuffer = 0;
    status.curDisplayBuffer = 0;
    status.curVIOriginReg = 0;

    status.primitiveType = PRIM_TRI1;

    status.lastPurgeTimeTime = 0;       /* Time textures were last purged */

    status.UseLargerTile[0] = false;
    status.LargerTileRealLeft[0] = status.LargerTileRealLeft[1] = 0;
    memset(&g_ZI_saves, 0, sizeof(RenderTextureInfo)*2);

    for( i=0; i<8; i++ )
    {
        memset(&gRDP.tilesinfo[i], 0, sizeof(TileAdditionalInfo));
        memset(&gDP.tiles[i], 0, sizeof(struct gDPTile));
    }
    memset(g_tmemLoadAddrMap, 0, sizeof(g_tmemLoadAddrMap));

    for( i=0; i<MAX_UCODE_INFO; i++ )
    {
        memset(&ucodeInfo[i], 0, sizeof(UcodeInfo));
    }

    status.bUseModifiedUcodeMap = false;
    status.ucodeHasBeenSet = false;
    status.bAllowLoadFromTMEM = true;

    memset(&lastUcodeInfo, 0, sizeof(UcodeInfo));
    memset(&UsedUcodes, 0, sizeof(UsedUcodes));
    memset(&g_TmemFlag, 0, sizeof(g_TmemFlag));
    memset(&g_RecentCIInfo, 0, sizeof(RecentCIInfo)*5);
    memset(&g_RecentVIOriginInfo, 0, sizeof(RecentViOriginInfo)*5);
    memset(&g_ZI_saves, 0, sizeof(RenderTextureInfo)*2);
    memset(&g_ZI, 0, sizeof(SetImgInfo));
    memset(&g_CI, 0, sizeof(SetImgInfo));
    memset(&g_TI, 0, sizeof(SetImgInfo));

    status.UseLargerTile[0] = status.UseLargerTile[1] = false;
    status.LargerTileRealLeft[0] = status.LargerTileRealLeft[1] = 0;
}



void RDP_Cleanup()
{
    if( status.bHandleN64RenderTexture )
        RiceFB_CloseRenderTexture(false);
    RiceImage_Destroy();
}

void RDP_SetUcodeMap(int ucode)
{
   status.bUseModifiedUcodeMap = false;
   switch( ucode )
   {
      case 0: /* Mario and demos */
         break;
      case 1: /* F3DEX GBI1 */
      case 20:
         break;
      case 2: /* Golden Eye */
         memcpy( &LoadedUcodeMap, &ucodeMap0, sizeof(UcodeMap));
         /* LoadedUcodeMap[9]=RSP_GBI1_Sprite2DBase; */
         /* LoadedUcodeMap[0xaf]=RSP_GBI1_LoadUCode; */
         /* LoadedUcodeMap[0xb0]=RSP_GBI1_BranchZ; */
         LoadedUcodeMap[0xb4]=DLParser_RDPHalf_1_0xb4_GoldenEye;
         status.bUseModifiedUcodeMap = true;
         break;
      case 3: /* S2DEX GBI2 */
         break;
      case 4:
         memcpy( &LoadedUcodeMap, &ucodeMap0, sizeof(UcodeMap));
         LoadedUcodeMap[4]=RSP_Vtx_WRUS;
         LoadedUcodeMap[0xb1]=RSP_GBI1_Tri2;
         /* LoadedUcodeMap[9]=RSP_GBI1_Sprite2DBase; */
         /* LoadedUcodeMap[0xaf]=RSP_GBI1_LoadUCode; */
         /* LoadedUcodeMap[0xb0]=RSP_GBI1_BranchZ; */
         /* LoadedUcodeMap[0xb2]=RSP_GBI1_ModifyVtx; */
         status.bUseModifiedUcodeMap = true;
         break;
      case 5: /* F3DEX GBI2 */
         break;
      case 6: /* DKR, Jet Force Gemini, Mickey */
      case 11: /* DKR, Jet Force Gemini, Mickey */
         memcpy( &LoadedUcodeMap, &ucodeMap0, sizeof(UcodeMap));
         LoadedUcodeMap[1]=RSP_Mtx_DKR;
         LoadedUcodeMap[4]=RSP_Vtx_DKR;
         if( ucode == 11 )   LoadedUcodeMap[4]=RSP_Vtx_Gemini;
         LoadedUcodeMap[5]=RSP_DMA_Tri_DKR;
         LoadedUcodeMap[7]=RSP_DL_In_MEM_DKR;
         LoadedUcodeMap[0xbc]=RSP_MoveWord_DKR;
         LoadedUcodeMap[0xbf]=DLParser_Set_Addr_Ucode6;
         /* LoadedUcodeMap[9]=RSP_GBI1_Sprite2DBase; */
         /* LoadedUcodeMap[0xb0]=RSP_GBI1_BranchZ; */
         /* LoadedUcodeMap[0xb2]=RSP_GBI1_ModifyVtx; */
         status.bUseModifiedUcodeMap = true;
         break;
      case 7: /* S2DEX GBI1 */
         break;
      case 8: /* Ucode 0 with Sprite2D, Puzzle Master 64 */
         memcpy( &LoadedUcodeMap, &ucodeMap0, sizeof(UcodeMap));
         LoadedUcodeMap[RSP_SPRITE2D_BASE] = RSP_GBI_Sprite2D_PuzzleMaster64;
         LoadedUcodeMap[RSP_SPRITE2D_SCALEFLIP] = RSP_GBI1_Sprite2DScaleFlip;
         LoadedUcodeMap[RSP_SPRITE2D_DRAW] = RSP_GBI0_Sprite2DDraw;
         status.bUseModifiedUcodeMap = true;
         break;
      case 9: /* Perfect Dark */
         memcpy( &LoadedUcodeMap, &ucodeMap0, sizeof(UcodeMap));
         LoadedUcodeMap[4]=RSP_Vtx_PD;
         LoadedUcodeMap[7]=RSP_Set_Vtx_CI_PD;
         LoadedUcodeMap[0xb1]=RSP_Tri4_PD;
         LoadedUcodeMap[0xb4]=DLParser_RDPHalf_1_0xb4_GoldenEye;
         status.bUseModifiedUcodeMap = true;
         break;
      case 10: /* Conker BFD */
         memcpy( &LoadedUcodeMap, &ucodeMap5, sizeof(UcodeMap));
         LoadedUcodeMap[1]=RSP_Vtx_Conker;
         LoadedUcodeMap[0x10]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x11]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x12]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x13]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x14]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x15]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x16]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x17]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x18]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x19]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x1a]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x1b]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x1c]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x1d]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x1e]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0x1f]=DLParser_Tri4_Conker;
         LoadedUcodeMap[0xdb]=DLParser_MoveWord_Conker;
         LoadedUcodeMap[0xdc]=DLParser_MoveMem_Conker;
         status.bUseModifiedUcodeMap = true;
         break;
      case 12: /* Silicon Velley, Space Station */
         memcpy( &LoadedUcodeMap, &ucodeMap1, sizeof(UcodeMap));
         LoadedUcodeMap[0x01]=RSP_GBI0_Mtx;
         status.bUseModifiedUcodeMap = true;
         break;
      case 13: /* modified S2DEX */
         memcpy( &LoadedUcodeMap, &ucodeMap7, sizeof(UcodeMap));
         /* LoadedUcodeMap[S2DEX_BG_1CYC] = ucodeMap1[S2DEX_BG_1CYC]; */
         LoadedUcodeMap[S2DEX_OBJ_RECTANGLE] = ucodeMap1[S2DEX_OBJ_RECTANGLE];
         LoadedUcodeMap[S2DEX_OBJ_SPRITE] = ucodeMap1[S2DEX_OBJ_SPRITE];
         /* LoadedUcodeMap[S2DEX_OBJ_RENDERMODE] = ucodeMap1[S2DEX_OBJ_RENDERMODE]; */
         /* LoadedUcodeMap[S2DEX_OBJ_RECTANGLE_R] = ucodeMap1[S2DEX_OBJ_RECTANGLE_R]; */
         LoadedUcodeMap[S2DEX_RDPHALF_0] = ucodeMap1[S2DEX_RDPHALF_0];
         status.bUseModifiedUcodeMap = true;
         break;
      case 14: /* OgreBattle Background */
         memcpy( &LoadedUcodeMap, &ucodeMap5, sizeof(UcodeMap));
         LoadedUcodeMap[0xda] = DLParser_OgreBatter64BG;
         LoadedUcodeMap[0xdc] = RSP_S2DEX_OBJ_MOVEMEM;
         status.bUseModifiedUcodeMap = true;
         break;
      case 15: /* Ucode 0 with Sprite2D */
         memcpy( &LoadedUcodeMap, &ucodeMap0, sizeof(UcodeMap));
         LoadedUcodeMap[RSP_SPRITE2D_BASE] = RSP_GBI_Sprite2DBase;
         LoadedUcodeMap[RSP_SPRITE2D_SCALEFLIP] = RSP_GBI1_Sprite2DScaleFlip;
         LoadedUcodeMap[RSP_SPRITE2D_DRAW] = RSP_GBI0_Sprite2DDraw;
         status.bUseModifiedUcodeMap = true;
         break;
      case 16: /* Star Wars Shadow Of The Empire */
         memcpy( &LoadedUcodeMap, &ucodeMap0, sizeof(UcodeMap));
         LoadedUcodeMap[4]=RSP_Vtx_ShadowOfEmpire;
         status.bUseModifiedUcodeMap = true;
         break;
      case 17:    /* Indiana Jones, does not work anyway */
         memcpy( &LoadedUcodeMap, &ucodeMap1, sizeof(UcodeMap));
         LoadedUcodeMap[0]=DLParser_Ucode8_0x0;
         /* LoadedUcodeMap[1]=RSP_RDP_Nothing; */
         LoadedUcodeMap[2]=DLParser_RS_Color_Buffer;
         LoadedUcodeMap[3]=DLParser_RS_MoveMem;
         LoadedUcodeMap[4]=DLParser_RS_Vtx_Buffer;
         LoadedUcodeMap[5]=DLParser_Ucode8_0x05;
         LoadedUcodeMap[6]=DLParser_Ucode8_DL;
         LoadedUcodeMap[7]=DLParser_Ucode8_JUMP;
         LoadedUcodeMap[8]=RSP_RDP_Nothing;
         LoadedUcodeMap[9]=RSP_RDP_Nothing;
         LoadedUcodeMap[10]=RSP_RDP_Nothing;
         LoadedUcodeMap[11]=RSP_RDP_Nothing;
         LoadedUcodeMap[0x80]=DLParser_RS_Block;
         LoadedUcodeMap[0xb4]=DLParser_Ucode8_0xb4;
         LoadedUcodeMap[0xb5]=DLParser_Ucode8_0xb5;
         LoadedUcodeMap[0xb8]=DLParser_Ucode8_EndDL;
         LoadedUcodeMap[0xbc]=DLParser_Ucode8_0xbc;
         LoadedUcodeMap[0xbd]=DLParser_Ucode8_0xbd;
         LoadedUcodeMap[0xbe]=DLParser_RS_0xbe;
         LoadedUcodeMap[0xbF]=DLParser_Ucode8_0xbf;
         LoadedUcodeMap[0xe4]=DLParser_TexRect_Last_Legion;
         status.bUseModifiedUcodeMap = true;
         break;
      case 18: /* World Driver Championship */
         memcpy( &LoadedUcodeMap, &ucodeMap1, sizeof(UcodeMap));
         LoadedUcodeMap[0xe]=DLParser_RSP_DL_WorldDriver;
         LoadedUcodeMap[0x2]=DLParser_RSP_Pop_DL_WorldDriver;
         LoadedUcodeMap[0xdf]=DLParser_RSP_Pop_DL_WorldDriver;
         LoadedUcodeMap[0x6]=RSP_RDP_Nothing;
         status.bUseModifiedUcodeMap = true;
         break;
      case 19: /* Last Legion UX */
         memcpy( &LoadedUcodeMap, &ucodeMap1, sizeof(UcodeMap));
         LoadedUcodeMap[0x80]=DLParser_RSP_Last_Legion_0x80;
         LoadedUcodeMap[0x00]=DLParser_RSP_Last_Legion_0x00;
         LoadedUcodeMap[0xe4]=DLParser_TexRect_Last_Legion;
         status.bUseModifiedUcodeMap = true;
         break;
      default:
         memcpy( &LoadedUcodeMap, &ucodeMap5, sizeof(UcodeMap));
         status.bUseModifiedUcodeMap = true;
         break;
   }

}

/* the ucode set draws lines: L3DEX or L3DEX2 */
static bool ucodeLines;

/* the line ucodes' commands over F3DEX's (GBI1) or F3DEX2's: lines, and
   triangles as outlines */
static void RDP_SetLineUcodeMap(int ucode)
{
   if (!status.bUseModifiedUcodeMap)
      memcpy( &LoadedUcodeMap, ucodeMaps[ucode], sizeof(UcodeMap));
   if (ucode == 5)
   {
      LoadedUcodeMap[0x05] = RSP_L3DEX2_Tri1;
      LoadedUcodeMap[0x06] = RSP_L3DEX2_Tri2;
      LoadedUcodeMap[0x08] = RSP_L3DEX2_Line3D;
   }
   else
   {
      LoadedUcodeMap[0xbf] = RSP_L3DEX_Tri1;
      LoadedUcodeMap[0xb1] = RSP_L3DEX_Tri2;
      LoadedUcodeMap[0xb5] = RSP_L3DEX_Line3D;
   }
   status.bUseModifiedUcodeMap = true;
}

void RSP_SetUcode(int ucode, bool lines, uint32_t ucStart, uint32_t ucDStart, uint32_t ucSize)
{
    g_otherModeOfRDP = ucode == 7 || ucode == 13 || ucode == 20;

    /* the line ucodes are F3DEX's and F3DEX2's (ucodes 1 and 5) */
    lines = lines && (ucode == 1 || ucode == 5);
    if( status.ucodeHasBeenSet && gRSP.ucode == ucode && ucodeLines == lines )
        return;

    status.ucodeHasBeenSet = true;

    if( ucode < 0 )
        ucode = 5;

    RDP_SetUcodeMap(ucode);
    ucodeLines = lines;
    if( lines )
        RDP_SetLineUcodeMap(ucode);
    if( status.bUseModifiedUcodeMap )
        currentUcodeMap = &LoadedUcodeMap[0];
    else
        currentUcodeMap = *ucodeMaps[ucode];

    gRSP.vertexMult = vertexMultVals[ucode];

    gRSP.ucode = ucode;

    lastUcodeInfo.used = true;
    if( ucStart == 0 )
    {
        lastUcodeInfo.ucStart = g_pOSTask->t.ucode;
        lastUcodeInfo.ucDStart = g_pOSTask->t.ucode_data;
        lastUcodeInfo.ucSize = g_pOSTask->t.ucode_size;
    }
    else
    {
        lastUcodeInfo.ucStart = ucStart;
        lastUcodeInfo.ucDStart = ucDStart;
        lastUcodeInfo.ucSize = ucSize;
    }
}

/* ***************************************************************************** */

/* ***************************************************************************** */
static uint32_t DLParser_IdentifyUcodeFromString( const unsigned char * str_ucode )
{
   const unsigned char str_ucode0[] = "RSP SW Version: 2.0";
   const unsigned char str_ucode1[] = "RSP Gfx ucode ";

   if ( strncasecmp( (char*)str_ucode, (char*)str_ucode0, strlen((char*)str_ucode0) ) == 0 )
      return 0;

   if ( strncasecmp( (char*)str_ucode, (char*)str_ucode1, strlen((char*)str_ucode1) ) == 0 )
   {
      /* (0.95 and 0.96 are GBI1's too) */
      if( strstr((char*)str_ucode,"1.") != 0 || strstr((char*)str_ucode," 0.9") != 0 )
      {
         if( strstr((char*)str_ucode,"S2DEX") != 0 )
            return 7;
         return 1;
      }
      else if( strstr((char*)str_ucode,"2.") != 0 )
      {
         if( strstr((char*)str_ucode,"S2DEX") != 0 )
            return 3;
         return 5;
      }
   }

   return 5;
}

/* ***************************************************************************** */

/* ***************************************************************************** */
static uint32_t DLParser_IdentifyUcode( uint32_t crc_size, uint32_t crc_800, char* str )
{
    uint32_t i;
    for ( i = 0; i < sizeof(g_UcodeData)/sizeof(UcodeData); i++ )
    {
        if ( crc_800 == g_UcodeData[i].crc_800 )
        {
            status.bUcodeIsKnown = true;
            return g_UcodeData[i].ucode;
        }
    }

    status.bUcodeIsKnown = false;
    return ~0;
}

uint32_t DLParser_CheckUcode(uint32_t ucStart, uint32_t ucDStart, uint32_t ucSize, uint32_t ucDSize)
{
    uint32_t base;
    int usedUcodeIndex;
    unsigned char str[300];
    if( options.enableHackForGames == HACK_FOR_ROGUE_SQUADRON )
    {
        ucodeCheckedLines = false;
        ucodeTurbo3D      = 0;
        return 17;
    }

    /* Check the used ucode table first */
    usedUcodeIndex = 0;
    for( usedUcodeIndex=0; (unsigned int)usedUcodeIndex<maxUsedUcodes; usedUcodeIndex++ )
    {
        if(!UsedUcodes[usedUcodeIndex].used)
            break;

        if( UsedUcodes[usedUcodeIndex].ucStart == ucStart && UsedUcodes[usedUcodeIndex].ucSize == ucSize &&
            UsedUcodes[usedUcodeIndex].ucDStart == ucDStart /*&& UsedUcodes[usedUcodeIndex].ucDSize == ucDSize*/ )
        {
            lastUcodeInfo.ucStart = ucStart;
            lastUcodeInfo.used = true;
            lastUcodeInfo.ucDStart = ucDStart;
            lastUcodeInfo.ucSize = ucSize;
            ucodeCheckedLines = UsedUcodes[usedUcodeIndex].lines;
            ucodeTurbo3D      = UsedUcodes[usedUcodeIndex].turbo3d;
            gRSP.noNear       = UsedUcodes[usedUcodeIndex].noNear;
            gRSP.branchByW    = UsedUcodes[usedUcodeIndex].branchByW;
            gRSP.bCullsAsF3D  = UsedUcodes[usedUcodeIndex].cullsAsF3D;
            return UsedUcodes[usedUcodeIndex].ucode;
        }
    }

    base = ucDStart & 0x1fffffff;
    str[0] = 0;
    if( base < g_dwRamSize+0x1000 )
    {
       uint32_t i;
       int8_t *rdram_s8 = (int8_t*)gfx_info.RDRAM;
        for ( i = 0; i < 0x1000 - 2; i++ )
        {
            if ( rdram_s8[ base + BYTE4_XOR_BE(i+0) ] == 'R' &&
                 rdram_s8[ base + BYTE4_XOR_BE(i+1) ] == 'S' &&
                 rdram_s8[ base + BYTE4_XOR_BE(i+2) ] == 'P' )
            {
                unsigned char * p = str;
                /* str is later strcpy'd verbatim into rspstr[200] and
                 * gLastMicrocodeString[300]; rdram is guest data, so
                 * bound the copy to the smallest destination and to the
                 * 0x1000 scan window to keep it in RDRAM. */
                while ( i < 0x1000
                        && (uint32_t)(p - str) < sizeof(UsedUcodes[0].rspstr) - 1
                        && rdram_s8[ base + BYTE4_XOR_BE(i) ] >= ' ')
                {
                    *p++ = rdram_s8[ base + BYTE4_XOR_BE(i) ];
                    i++;
                }
                *p++ = 0;
                break;
            }
        }
    }

    /* if ( strcmp( str, gLastMicrocodeString ) != 0 ) */
    {
       uint32_t ucode;
       uint32_t crc_800;
       uint32_t crc_size;
       uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
       /* uint32_t size = ucDSize; */
       base = ucStart & 0x1fffffff;
       crc_size = ComputeCRC32( 0, &rdram_u8[ base ], 8); /* size ); */
       crc_800 = ComputeCRC32( 0, &rdram_u8[ base ], 0x800 );
       ucode = DLParser_IdentifyUcode( crc_size, crc_800, (char*)str );
       if ( (int)ucode == ~0 )
       {
          ucode = DLParser_IdentifyUcodeFromString(str);
          if ( (int)ucode == ~0 )
             ucode=5;
       }

       /* DLParser_SetuCode( ucode ); */
       ucodeTurbo3D = RSP_WhichTurbo3D(ucStart, ucDStart);
       if ( ucodeTurbo3D )
          ucode = 0;

       strcpy( (char*)gLastMicrocodeString, (char*)str );
       /* the line ucodes say so: "RSP Gfx ucode L3DEX ..." */
       ucodeCheckedLines = strstr((char*)str, "L3DEX") != NULL;

       if( usedUcodeIndex >= MAX_UCODE_INFO )
          usedUcodeIndex = rand()%MAX_UCODE_INFO;

       UsedUcodes[usedUcodeIndex].ucStart = ucStart;
       UsedUcodes[usedUcodeIndex].ucSize = ucSize;
       UsedUcodes[usedUcodeIndex].ucDStart = ucDStart;
       UsedUcodes[usedUcodeIndex].ucDSize = ucDSize;
       UsedUcodes[usedUcodeIndex].ucode = ucode;
       UsedUcodes[usedUcodeIndex].crc_800 = crc_800;
       UsedUcodes[usedUcodeIndex].crc_size = crc_size;
       UsedUcodes[usedUcodeIndex].used = true;
       UsedUcodes[usedUcodeIndex].lines = ucodeCheckedLines;
       UsedUcodes[usedUcodeIndex].turbo3d = ucodeTurbo3D;
       UsedUcodes[usedUcodeIndex].noNear = gRSP.noNear = rsp_clip_no_near(gfx_info.RDRAM, g_dwRamSize, ucDStart) != 0;
       UsedUcodes[usedUcodeIndex].branchByW = gRSP.branchByW = rsp_branch_by_w(gfx_info.RDRAM, g_dwRamSize, ucDStart);
       UsedUcodes[usedUcodeIndex].cullsAsF3D = gRSP.bCullsAsF3D = rsp_ucode_culls_as_f3d(gfx_info.RDRAM, g_dwRamSize, ucDStart) != 0;
       strcpy( UsedUcodes[usedUcodeIndex].rspstr, (char*)str );

       /* what the next task's is held to: RSP_SetUcode leaves it where the
        * ucode is of the same number */
       lastUcodeInfo.ucStart = ucStart;
       lastUcodeInfo.used = true;
       lastUcodeInfo.ucDStart = ucDStart;
       lastUcodeInfo.ucSize = ucSize;

       TRACE2("New ucode has been detected:\n%s, ucode=%d", str, ucode);

       return ucode;
    }
}

extern int dlistMtxCount;
static void RSP_RunTurbo3D(uint32_t list, int which);

void DLParser_Process(OSTask * pTask)
{
    uint32_t *rdram_u32 = (uint32_t*)gfx_info.RDRAM;

    dlistMtxCount = 0;
    bHalfTxtScale = false;

    if ( !rice_render.started)
    {
        TriggerDPInterrupt();
        TriggerSPInterrupt();
        return;
    }

    status.bScreenIsDrawn = true;

    if( currentRomOptions.N64RenderToTextureEmuType != TXT_BUF_NONE && defaultRomOptions.bSaveVRAM )
        RiceFB_CheckRenderTextureCRCInRDRAM();

    g_pOSTask = pTask;
    
    DebuggerPauseCountN( NEXT_DLIST );
    status.gRDPTime = (uint32_t) SDL_GetTicks();

    status.gDlistCount++;
    RiceImage_StartList();

    if ( lastUcodeInfo.ucStart != (uint32_t)(pTask->t.ucode) )
    {
        uint32_t ucode = DLParser_CheckUcode(pTask->t.ucode, pTask->t.ucode_data, pTask->t.ucode_size, pTask->t.ucode_data_size);
        RSP_SetUcode(ucode, ucodeCheckedLines, pTask->t.ucode, pTask->t.ucode_data, pTask->t.ucode_size);
    }

    rsp_s2dex_reset_status(gSP.status);
    /* in the microcode's data, which a task comes with, there are none */
    memset(gSP.segment, 0, sizeof(gSP.segment));
    gRSP.clipRatio = RSP_CLIP_DEFAULT_RATIO(gRSP.ucode == 0);
    gSP.objRendermode = 0;
    rsp_othermode_start(&g_ownOtherMode, gfx_info.RDRAM, g_dwRamSize, (uint32_t)pTask->t.ucode_data);
    rsp_othermode_start_f3dex2(&g_ownOtherMode2, gfx_info.RDRAM, g_dwRamSize, (uint32_t)pTask->t.ucode_data,
          gDP.otherMode.h, gDP.otherMode.l);

    /* Initialize stack */
    status.bN64FrameBufferIsUsed = false;
    __RSP.PCi =0;
    __RSP.PC[__RSP.PCi]        = (uint32_t)pTask->t.data_ptr;
    __RSP.countdown[__RSP.PCi] = MAX_DL_COUNT;

    /* Check if we need to purge (every 5 milliseconds) */
    if (status.gRDPTime - status.lastPurgeTimeTime > 5)
    {
        TextureManager_PurgeOldTextures();
        status.lastPurgeTimeTime = status.gRDPTime;
    }

    status.dwNumDListsCulled = 0;
    status.dwNumTrisRendered = 0;
    status.dwNumTrisClipped = 0;
    status.dwNumVertices = 0;
    status.dwBiggestVertexIndex = 0;

    if( g_curRomInfo.bForceScreenClear && rice_gc_need_clean_scene )
    {
        RiceGL_ClearBuffer(true,true);
        rice_gc_need_clean_scene = false;
    }

    SetVIScales();
    RiceRender_RenderReset();
    RiceRender_SetViewport(0, 0, windowSetting.uViWidth, windowSetting.uViHeight, 0x3FF);

    if (ucodeTurbo3D)
        RSP_RunTurbo3D((uint32_t)pTask->t.data_ptr, ucodeTurbo3D);
    else
    {
        /* The main loop */
        while( __RSP.PCi >= 0 )
        {
            Gfx *pgfx;
            status.gUcodeCount++;

            /* one that runs off the end of RDRAM: no list ends there without
             * its end (a command may look at the next) */
            if (__RSP.PC[__RSP.PCi] > g_dwRamSize - 16)
                break;
            pgfx = (Gfx*)&rdram_u32[(__RSP.PC[__RSP.PCi]>>2)];
            __RSP.PC[__RSP.PCi] += 8;
            currentUcodeMap[pgfx->words.w0 >>24](pgfx);

            if ( __RSP.PCi >= 0 && --__RSP.countdown[__RSP.PCi] < 0 )
                __RSP.PCi--;
        }

    }

    RiceImage_EndList();

    if( gRSP.ucode >= 17)
        TriggerDPInterrupt();
    TriggerSPInterrupt();
}



/*                   Util Functions */



void RDP_NOIMPL_WARN(const char* op)
{
}


void RSP_GBI1_Noop(Gfx *gfx)
{
    /* Do nothing. (It is a no-op after all). */
}


void RDP_GFX_PopDL()
{
    __RSP.PCi--;
}


/* F3DEX2's bits of the geometry mode, where they are not the others' */
#define RSP_ZELDA_CULL_BACK           0x00000200
#define RSP_ZELDA_CULL_FRONT          0x00000400
#define RSP_ZELDA_SHADING_SMOOTH      0x00200000

void RSP_GFX_InitGeometryMode()
{
    /* F3DEX2's vertices are taken last to first: a face is the other way
     * round, and the first one the third */
    const bool gbi2     = gRSP.bGeometryGBI2;
    bool bCullFront     = (gSP.geometryMode & (gbi2 ? RSP_ZELDA_CULL_FRONT : G_CULL_FRONT)) ? true : false;
    bool bCullBack      = (gSP.geometryMode & (gbi2 ? RSP_ZELDA_CULL_BACK : G_CULL_BACK)) ? true : false;
    bool bSmooth        = (gSP.geometryMode & (gbi2 ? RSP_ZELDA_SHADING_SMOOTH : G_SHADING_SMOOTH)) ? true : false;

    if( bCullFront && bCullBack && !gbi2 ) /* should never cull front */
        bCullFront = false;

    gRSP.flatVertex = bSmooth || !(gSP.geometryMode & G_SHADE) ? 0 : gbi2 ? 3 : 1;

    RiceGL_SetCullMode(bCullFront, bCullBack);
    
    RiceRender_SetFogEnable( gSP.geometryMode & G_FOG ? true : false );
    SetTextureGen((gSP.geometryMode & G_TEXTURE_GEN) ? true : false );
    SetLighting( (gSP.geometryMode & G_LIGHTING ) ? true : false );
    RiceGL_ZBufferEnable( gSP.geometryMode & G_ZBUFFER );
}



/*                   DP Ucodes */



void DLParser_SetKeyGB(Gfx *gfx)
{
    DP_Timing(DLParser_SetKeyGB);

    gRDP.keyB = ((gfx->words.w1)>>8)&0xFF;
    gRDP.keyG = ((gfx->words.w1)>>24)&0xFF;
    gRDP.fvKeyCenter[1] = gRDP.keyG/255.0f;
    gRDP.fvKeyCenter[2] = gRDP.keyB/255.0f;
    gRDP.fvKeyScale[1]  = (((gfx->words.w1)>>16)&0xFF)/255.0f;
    gRDP.fvKeyScale[2]  = ((gfx->words.w1)&0xFF)/255.0f;
    gRDP.keyA = (gRDP.keyR+gRDP.keyG+gRDP.keyB)/3;
    gRDP.fKeyA = gRDP.keyA/255.0f;
}
void DLParser_SetKeyR(Gfx *gfx)
{
    DP_Timing(DLParser_SetKeyR);

    gRDP.keyR = ((gfx->words.w1)>>8)&0xFF;
    gRDP.fvKeyCenter[0] = gRDP.keyR/255.0f;
    gRDP.fvKeyScale[0]  = ((gfx->words.w1)&0xFF)/255.0f;
    gRDP.keyA = (gRDP.keyR+gRDP.keyG+gRDP.keyB)/3;
    gRDP.fKeyA = gRDP.keyA/255.0f;
}

void DLParser_SetConvert(Gfx *gfx)
{
    /* of nine bits with a sign: the texture unit's, K0 to K3, and the
     * combiner's two */
    const int k0 = SIGN(((gfx->words.w0)>>13)&0x1FF, 9);
    const int k1 = SIGN(((gfx->words.w0)>>4)&0x1FF, 9);
    const int k2 = SIGN((((gfx->words.w0)&0xF)<<5)|(((gfx->words.w1)>>27)&0x1F), 9);
    const int k3 = SIGN(((gfx->words.w1)>>18)&0x1FF, 9);
    int k4 = ((gfx->words.w1)>>9)&0x1FF;
    int k5 = (gfx->words.w1)&0x1FF;
    DP_Timing(DLParser_SetConvert);

    if (gDP.convert.k0 != k0 || gDP.convert.k1 != k1 || gDP.convert.k2 != k2 || gDP.convert.k3 != k3)
        gRDP.textureIsChanged = true; /* a YUV texture's colors */
    gDP.convert.k0 = k0;
    gDP.convert.k1 = k1;
    gDP.convert.k2 = k2;
    gDP.convert.k3 = k3;

    gRDP.fvKeyCenter[3] = (k4 > 0xFF ? k4 - 0x200 : k4)/255.0f;
    gRDP.fvKeyScale[3]  = (k5 > 0xFF ? k5 - 0x200 : k5)/255.0f;
}
void DLParser_SetPrimDepth(Gfx *gfx)
{
    uint32_t dwDZ;
    uint32_t dwZ;
    DP_Timing(DLParser_SetPrimDepth);
    dwZ = ((gfx->words.w1) >> 16) & 0xFFFF;
    dwDZ = ((gfx->words.w1)      ) & 0xFFFF;

    SetPrimitiveDepth(dwZ, dwDZ);
}

void DLParser_RDPSetOtherMode(Gfx *gfx)
{
    DP_Timing(DLParser_RDPSetOtherMode);
    g_ownOtherMode2.h      = (gfx->words.w0);
    g_ownOtherMode2.l      = (gfx->words.w1);
    gRDP.otherMode._u32[1] = (gfx->words.w0);   /* High */
    gRDP.otherMode._u32[0] = (gfx->words.w1);   /* Low */
    RiceRender_UpdateMux();

    if( gDP.otherMode.h != ((gfx->words.w0) & 0x0FFFFFFF) )
    {
        uint32_t dwTextFilt;
        if( (gDP.otherMode.h ^ (gfx->words.w0)) & RDP_YUV_MODE_BITS )
            gRDP.textureIsChanged = true;
        gDP.otherMode.h = ((gfx->words.w0) & 0x0FFFFFFF);

        dwTextFilt = (gDP.otherMode.h >> G_MDSFT_TEXTFILT)&0x3;
        RiceRender_SetTextureFilter(dwTextFilt << G_MDSFT_TEXTFILT);
    }

    if( gDP.otherMode.l != (gfx->words.w1) )
    {
        uint32_t dwAlphaTestMode;
        bool bZUpdate;
        bool bZCompare;
        gDP.otherMode.l = (gfx->words.w1);

        bZCompare = (gDP.otherMode.l & Z_COMPARE) ? true : false;
        bZUpdate = (gDP.otherMode.l & Z_UPDATE)  ? true : false;

        RiceGL_SetZCompare( bZCompare );
        RiceGL_SetZUpdate( bZUpdate );

        dwAlphaTestMode = (gDP.otherMode.l >> G_MDSFT_ALPHACOMPARE) & 0x3;

        if ((dwAlphaTestMode) != 0)
            rice_combiner.alphaTest = true;
        else
            rice_combiner.alphaTest = false;
    }

}



void DLParser_RDPLoadSync(Gfx *gfx) 
{ 
    DP_Timing(DLParser_RDPLoadSync);
}

void DLParser_RDPPipeSync(Gfx *gfx) 
{ 
    DP_Timing(DLParser_RDPPipeSync);
}
void DLParser_RDPTileSync(Gfx *gfx) 
{ 
    DP_Timing(DLParser_RDPTileSync);
}

void DLParser_RDPFullSync(Gfx *gfx)
{ 
    DP_Timing(DLParser_RDPFullSync);
    TriggerDPInterrupt();
}


void DLParser_SetScissor(Gfx *gfx)
{
   ScissorType tempScissor;
   uint32_t w0 = gfx->words.w0;
   uint32_t w1 = gfx->words.w1;
   DP_Timing(DLParser_SetScissor);

   /* The coords are all in 8:2 fixed point */
   ricegDPSetScissor(
         &tempScissor,           /* tempScissor */
         (w1 >> 24) & 0x03,      /* mode */
         (w0 >> 12) & 0xFFF,     /* ulx */
         (w0 >>  0) & 0xFFF,     /* uly */
         (w1 >> 12) & 0xFFF,     /* lrx */
         (w1 >>  0) & 0xFFF      /* lry */
         );

   tempScissor.left    = tempScissor.x0/4;
   tempScissor.top     = tempScissor.y0/4;
   tempScissor.right   = tempScissor.x1/4;
   tempScissor.bottom  = tempScissor.y1/4;

   if( options.bEnableHacks )
   {
      if( g_CI.dwWidth == 0x200 && tempScissor.right == 0x200 )
      {
         uint32_t width = *gfx_info.VI_WIDTH_REG & 0xFFF;

         if( width != 0x200 )
         {
            /* Hack for RE2 */
            tempScissor.bottom = tempScissor.right*tempScissor.bottom/width;
            tempScissor.right = width;
         }

      }
   }

   if( gRDP.scissor.left != tempScissor.left || gRDP.scissor.top != tempScissor.top ||
         gRDP.scissor.right != tempScissor.right || gRDP.scissor.bottom != tempScissor.bottom ||
         gRSP.real_clip_scissor_left != tempScissor.left || gRSP.real_clip_scissor_top != tempScissor.top ||
         gRSP.real_clip_scissor_right != tempScissor.right || gRSP.real_clip_scissor_bottom != tempScissor.bottom)
   {
      memcpy(&(gRDP.scissor), &tempScissor, sizeof(ScissorType) );
      if( !status.bHandleN64RenderTexture && !RiceImage_Current() )
         SetVIScales();
      /* a higher one than the image is made anew where it is drawn to */
      if (RiceImage_Current() && gRDP.scissor.bottom > (int)RiceImage_Current()->height)
         status.bCIBufferIsRendered = false;

      if(  options.enableHackForGames == HACK_FOR_SUPER_BOWLING && g_CI.dwAddr%0x100 != 0 )
      {
         /* right half screen */
         gRDP.scissor.left += 160;
         gRDP.scissor.right += 160;
         RiceRender_SetViewport(160, 0, 320, 240, 0xFFFF);
      }

      RiceGL_UpdateClipRectangle();
      RiceRender_UpdateScissor();
      RiceGL_ViewportN64();
   }

   /* TXTRBUF_DETAIL_DUMP(DebuggerAppendMsg("SetScissor: x0=%d y0=%d x1=%d y1=%d mode=%d", gRDP.scissor.left, gRDP.scissor.top, */
   /* gRDP.scissor.right, gRDP.scissor.bottom, gRDP.scissor.mode);); */
}

void DLParser_FillRect(Gfx *gfx)
{ 
   uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
   DP_Timing(DLParser_FillRect);   /* fix me */
   status.primitiveType = PRIM_FILLRECT;

   if( status.bN64IsDrawingTextureBuffer && frameBufferOptions.bIgnore )
      return;

   if( options.enableHackForGames == HACK_FOR_MARIO_TENNIS && !__RSP.bLLE )
   {
      uint32_t dwPC = __RSP.PC[__RSP.PCi];       /* This points to the next instruction */
      uint32_t w2   = *(uint32_t *)(rdram_u8 + dwPC);

      if( (w2>>24) == G_FILLRECT )
      {
         /* Mario Tennis, a lot of FillRect ucodes, skip all of them */
         while( (w2>>24) == G_FILLRECT )
         {
            dwPC += 8;
            w2 = *(uint32_t *)(rdram_u8 + dwPC);
         }

         __RSP.PC[__RSP.PCi] = dwPC;
         return;
      }
   }

   ricegDPFillRect(
         (((gfx->words.w1)>>12)&0xFFF)/4,    /* ulx */
         (((gfx->words.w1)>>0 )&0xFFF)/4,    /* uly */
         (((gfx->words.w0)>>12)&0xFFF)/4,    /* lrx */
         (((gfx->words.w0)>>0 )&0xFFF)/4     /* lry */
         );
}


#define STORE_CI    {g_CI.dwAddr = dwNewAddr;g_CI.dwFormat = dwFmt;g_CI.dwSize = dwSiz;g_CI.dwWidth = dwWidth;g_CI.bpl=dwBpl;}

void DLParser_SetCImg(Gfx *gfx)
{
    SetImgInfo newCI;
    uint32_t dwFmt        = gfx->setimg.fmt;
    uint32_t dwSiz        = gfx->setimg.siz;
    uint32_t dwWidth      = gfx->setimg.width + 1;
    uint32_t dwNewAddr    = RSPSegmentAddr((gfx->setimg.addr)) & 0x00FFFFFF ;
    uint32_t dwBpl        = dwWidth << dwSiz >> 1;

    TXTRBUF_DETAIL_DUMP(DebuggerAppendMsg("SetCImg: Addr=0x%08X, Fmt:%s-%sb, Width=%d\n", dwNewAddr, pszImgFormat[dwFmt], pszImgSize[dwSiz], dwWidth););

    if( dwFmt == G_IM_FMT_YUV || dwFmt == G_IM_FMT_IA )
    {
        WARNING(TRACE4("Check me:  SetCImg Addr=0x%08X, Fmt:%s-%sb, Width=%d\n", 
            g_CI.dwAddr, pszImgFormat[dwFmt], pszImgSize[dwSiz], dwWidth));
    }

    if( g_CI.dwAddr == dwNewAddr && g_CI.dwFormat == dwFmt && g_CI.dwSize == dwSiz && g_CI.dwWidth == dwWidth )
    {
        TXTRBUF_OR_CI_DETAIL_DUMP({
            TRACE0("Set CIMG to the same address, no change, skipped");
            DebuggerAppendMsg("Pause after SetCImg: Addr=0x%08X, Fmt:%s-%sb, Width=%d\n", 
                g_CI.dwAddr, pszImgFormat[dwFmt], pszImgSize[dwSiz], dwWidth);
        });
        return;
    }

    if( status.bVIOriginIsUpdated == true && currentRomOptions.screenUpdateSetting==SCREEN_UPDATE_AT_1ST_CI_CHANGE )
    {
        status.bVIOriginIsUpdated=false;
        RiceGC_UpdateFrame();
        TXTRBUF_OR_CI_DETAIL_DUMP(TRACE0("Screen Update at 1st CI change"););
    }

    if( options.enableHackForGames == HACK_FOR_SUPER_BOWLING )
    {
        if( dwNewAddr%0x100 == 0 )
        {
            if( dwWidth < 320 )
            {
                /* Left half screen */
                gRDP.scissor.left = 0;
                gRDP.scissor.right = 160;
                RiceRender_SetViewport(0, 0, 160, 240, 0xFFFF);
                RiceGL_UpdateClipRectangle();
                RiceRender_UpdateScissor();
            }
            else
            {
                gRDP.scissor.left = 0;
                gRDP.scissor.right = 320;
                RiceRender_SetViewport(0, 0, 320, 240, 0xFFFF);
                RiceGL_UpdateClipRectangle();
                RiceRender_UpdateScissor();
            }
        }
        else
        {
            /* right half screen */
            gRDP.scissor.left = 160;
            gRDP.scissor.right = 320;
            gRSP.nVPLeftN = 160;
            gRSP.nVPRightN = 320;
            RiceGL_UpdateClipRectangle();
            RiceRender_UpdateScissor();
            RiceRender_SetViewport(160, 0, 320, 240, 0xFFFF);
        }
    }


    newCI.bpl      = dwBpl;
    newCI.dwAddr   = dwNewAddr;
    newCI.dwFormat = dwFmt;
    newCI.dwSize   = dwSiz;
    newCI.dwWidth  = dwWidth;

    if( !frameBufferOptions.bUpdateCIInfo )
    {
        RiceImage_Set(&newCI);
        STORE_CI;
        status.bCIBufferIsRendered = false;
        status.bN64IsDrawingTextureBuffer = false;

        TXTRBUF_DUMP(TRACE4("SetCImg : Addr=0x%08X, Fmt:%s-%sb, Width=%d\n", 
            g_CI.dwAddr, pszImgFormat[dwFmt], pszImgSize[dwSiz], dwWidth));
        return;
    }

    RiceFB_SetCIAddr(&newCI);
}

void DLParser_SetZImg(Gfx *gfx)
{
    uint32_t dwAddr;
    uint32_t dwWidth;
    uint32_t dwSiz;
    uint32_t dwFmt;
    DP_Timing(DLParser_SetZImg);

    dwFmt = gfx->setimg.fmt;
    dwSiz = gfx->setimg.siz;
    dwWidth = gfx->setimg.width + 1;
    dwAddr = RSPSegmentAddr((gfx->setimg.addr));

    if( dwAddr != g_ZI_saves[0].CI_Info.dwAddr )
    {
        g_ZI_saves[1].CI_Info.dwAddr    = g_ZI.dwAddr;
        g_ZI_saves[1].CI_Info.dwFormat  = g_ZI.dwFormat;
        g_ZI_saves[1].CI_Info.dwSize    = g_ZI.dwSize;
        g_ZI_saves[1].CI_Info.dwWidth   = g_ZI.dwWidth;
        g_ZI_saves[1].updateAtFrame     = g_ZI_saves[0].updateAtFrame;

        g_ZI_saves[0].CI_Info.dwAddr    = g_ZI.dwAddr   = dwAddr;
        g_ZI_saves[0].CI_Info.dwFormat  = g_ZI.dwFormat = dwFmt;
        g_ZI_saves[0].CI_Info.dwSize    = g_ZI.dwSize   = dwSiz;
        g_ZI_saves[0].CI_Info.dwWidth   = g_ZI.dwWidth  = dwWidth;
        g_ZI_saves[0].updateAtFrame     = status.gDlistCount;
    }
    else
    {
        g_ZI.dwAddr     = dwAddr;
        g_ZI.dwFormat   = dwFmt;
        g_ZI.dwSize     = dwSiz;
        g_ZI.dwWidth    = dwWidth;
    }
}

bool IsUsedAsDI(uint32_t addr)
{
    if( addr == g_ZI_saves[0].CI_Info.dwAddr )
        return true;
    if( addr == g_ZI_saves[1].CI_Info.dwAddr && status.gDlistCount - g_ZI_saves[1].updateAtFrame < 10 
          && g_ZI_saves[1].CI_Info.dwAddr != 0 )
       return true;
    return false;
}

void DLParser_SetCombine(Gfx *gfx)
{
    uint32_t dwMux1;
    uint32_t dwMux0;
    DP_Timing(DLParser_SetCombine);
    dwMux0 = (gfx->words.w0)&0x00FFFFFF;
    dwMux1 = (gfx->words.w1);
    RiceRender_SetMux(dwMux0, dwMux1);
}


void DLParser_SetFillColor(Gfx *gfx)
{
   ricegDPSetFillColor(gfx->setcolor.fillcolor);

   gRDP.originalFillColor = (gfx->setcolor.color);
}


void DLParser_SetFogColor(Gfx *gfx)
{
   ricegDPSetFogColor(gfx->setcolor.r, gfx->setcolor.g, gfx->setcolor.b,
         gfx->setcolor.a);
   FOG_DUMP(TRACE1("Set Fog color: %08X", gfx->setcolor.color));
}

void DLParser_SetBlendColor(Gfx *gfx)
{
    DP_Timing(DLParser_SetBlendColor);
    gRDP.blendColor = gfx->words.w1;
    RiceRender_SetAlphaRef(gfx->setcolor.a);
}


void DLParser_SetPrimColor(Gfx *gfx)
{
    DP_Timing(DLParser_SetPrimColor);
    SetPrimitiveColor( COLOR_RGBA(gfx->setcolor.r, gfx->setcolor.g, gfx->setcolor.b, gfx->setcolor.a), 
        gfx->setcolor.prim_min_level, gfx->setcolor.prim_level);
}

void DLParser_SetEnvColor(Gfx *gfx)
{
    DP_Timing(DLParser_SetEnvColor);

    ricegDPSetEnvColor(gfx->setcolor.r, gfx->setcolor.g, gfx->setcolor.b, gfx->setcolor.a);
}


/* A triangle of an RDP list, with the coefficients its opcode says it has. Its
 * points are on the screen already, and go to the GPU as vertices the RSP
 * has transformed do. */
static void RDP_ListTriangle(Gfx *gfx)
{
    const uint32_t *cmd = &gfx->words.w0;
    const bool texture = (cmd[0] >> 25 & 1) != 0;
    const bool persp = gRDP.otherMode.text_persp != 0;
    const bool cullFront = gRSP.bCullFront, cullBack = gRSP.bCullBack;
    const uint32_t curTile = gRSP.curTile;
    const double sx = 2.0 * windowSetting.fMultX / windowSetting.vpWidthW;
    const double sy = 2.0 * windowSetting.fMultY / windowSetting.vpHeightW;
    rdp_tri_point points[RDP_TRI_POINTS];
    unsigned i, n;
    int list;

    if (status.bN64IsDrawingTextureBuffer && frameBufferOptions.bIgnore)
        return;
    n = rdp_tri_points(cmd, persp, points, &list);
    if (n < 3)
        return;

    for (i = 0; i < n; i++)
    {
        const rdp_tri_point *p = &points[i];
        /* texels are divided by it: one without them is not cut to where it
         * is more than 0 */
        const float w = persp && texture ? (float)(4294901760.0 / p->w) : 1.0f;
        const float z = gRDP.otherMode.depth_source ? gRDP.fPrimitiveDepth * 2.0f - 1.0f
            : p->z < 2147483648.0 ? (float)(p->z / 1073741824.0 - 1.0) : 1.0f;

        SetVertexXYZ(i, (float)(p->x * sx - 1.0), (float)(1.0 - p->y * sy), z);
        g_vecProjected[i].w     = 1.0f / w;
        g_vtxTransformed[i].x   = g_vecProjected[i].x * w;
        g_vtxTransformed[i].y   = g_vecProjected[i].y * w;
        g_vtxTransformed[i].z   = z * w;
        g_vtxTransformed[i].w   = w;
        g_dwVtxDifColor[i]      = COLOR_RGBA(RDP_TRI_SHADE(p->r), RDP_TRI_SHADE(p->g), RDP_TRI_SHADE(p->b), RDP_TRI_SHADE(p->a));
        g_fVtxFog[i]            = RDP_TRI_SHADE(p->a) / 255.0f;
        /* in 32nds of a texel, as the RSP's are */
        g_fVtxTxtCoords[i].x    = !texture ? 0 : (float)(persp ? p->s / p->w * 32768.0 : p->s / 65536.0);
        g_fVtxTxtCoords[i].y    = !texture ? 0 : (float)(persp ? p->t / p->w * 32768.0 : p->t / 65536.0);
    }

    status.primitiveType = PRIM_TRI1;
    gSP.texture.level = cmd[0] >> 19 & 7;
    if (texture)
        ForceMainTextureIndex((cmd[0] >> 16) & 7);
    if (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled)
    {
        PrepareTextures();
        InitVertexTextureConstants();
    }
    RiceRender_SetCombinerAndBlender();

    if (list)
        for (i = 0; i + 2 < n; i += 3)
            PrepareTriangle(i, i + 1, i + 2);
    else
        for (i = 0; i + 2 < n; i++)
            PrepareTriangle(i, i + 1, i + 2);

    /* (it has no facing) */
    if (cullFront || cullBack)
        RiceGL_SetCullMode(false, false);
    /* nor, without its coefficients, a depth: the opcode has them or not */
    if (!(cmd[0] >> 24 & 1))
        gSP.geometryMode &= ~G_ZBUFFER;
    RiceRender_DrawTriangles();
    gSP.geometryMode |= G_ZBUFFER;
    if (cullFront || cullBack)
        RiceGL_SetCullMode(cullFront, cullBack);
    if (texture)
        ForceMainTextureIndex(curTile);
}

/* The RDP's own commands, by the low six bits of their first byte */
static void (* const rdpListMap[64])(Gfx *gfx) =
{
    RSP_GBI1_Noop,       RSP_RDP_Nothing,      RSP_RDP_Nothing,      RSP_RDP_Nothing,
    RSP_RDP_Nothing,     RSP_RDP_Nothing,      RSP_RDP_Nothing,      RSP_RDP_Nothing,
    RDP_ListTriangle,    RDP_ListTriangle,     RDP_ListTriangle,     RDP_ListTriangle,
    RDP_ListTriangle,    RDP_ListTriangle,     RDP_ListTriangle,     RDP_ListTriangle,
/* 10 */
    RSP_RDP_Nothing,     RSP_RDP_Nothing,      RSP_RDP_Nothing,      RSP_RDP_Nothing,
    RSP_RDP_Nothing,     RSP_RDP_Nothing,      RSP_RDP_Nothing,      RSP_RDP_Nothing,
    RSP_RDP_Nothing,     RSP_RDP_Nothing,      RSP_RDP_Nothing,      RSP_RDP_Nothing,
    RSP_RDP_Nothing,     RSP_RDP_Nothing,      RSP_RDP_Nothing,      RSP_RDP_Nothing,
/* 20 */
    RSP_RDP_Nothing,     RSP_RDP_Nothing,      RSP_RDP_Nothing,      RSP_RDP_Nothing,
    DLParser_TexRect,    DLParser_TexRectFlip, DLParser_RDPLoadSync, DLParser_RDPPipeSync,
    DLParser_RDPTileSync, DLParser_RDPFullSync, DLParser_SetKeyGB,   DLParser_SetKeyR,
    DLParser_SetConvert, DLParser_SetScissor,  DLParser_SetPrimDepth, DLParser_RDPSetOtherMode,
/* 30 */
    DLParser_LoadTLut,   RSP_RDP_Nothing,      DLParser_SetTileSize, DLParser_LoadBlock,
    DLParser_LoadTile,   DLParser_SetTile,     DLParser_FillRect,    DLParser_SetFillColor,
    DLParser_SetFogColor, DLParser_SetBlendColor, DLParser_SetPrimColor, DLParser_SetEnvColor,
    DLParser_SetCombine, DLParser_SetTImg,     DLParser_SetZImg,     DLParser_SetCImg
};

#include "RSP_Turbo3D.h"

/* a command of an RDP list, read where it is */
static void RDP_ListCommand(uint32_t w0, uint32_t w1)
{
    rdpListMap[__RSP.cmd]((Gfx*)__RDP.cmd);
}

void RDP_DLParser_Process(void)
{
    static RDPCommand commands[64];
    uint32_t segment[16];
    const uint32_t geometryMode = gSP.geometryMode, level = gSP.texture.level, flatVertex = gRSP.flatVertex;

    if (!rice_render.started)
    {
        TriggerDPInterrupt();
        return;
    }

    if (!commands[0])
    {
        unsigned i;
        for (i = 0; i < 64; i++)
            commands[i] = RDP_ListCommand;
    }

    /* as many lists as a frame is of count as one */
    if (RDP_FrameBegins())
    {
        status.gDlistCount++;
        status.gRDPTime = (uint32_t) SDL_GetTicks();
        /* Check if we need to purge (every 5 milliseconds) */
        if (status.gRDPTime - status.lastPurgeTimeTime > 5)
        {
            TextureManager_PurgeOldTextures();
            status.lastPurgeTimeTime = status.gRDPTime;
        }
    }
    status.bScreenIsDrawn = true;

    SetVIScales();
    RiceRender_RenderReset();
    RiceRender_SetViewport(0, 0, windowSetting.uViWidth, windowSetting.uViHeight, 0x3FF);

    /* what the RSP has set is not for these: they have the RDRAM's own
     * addresses, and the other modes alone say whether one is tested */
    memcpy(segment, gSP.segment, sizeof(segment));
    memset(gSP.segment, 0, sizeof(segment));
    if (geometryMode != G_ZBUFFER)
    {
        gSP.geometryMode = G_ZBUFFER;
        RSP_GFX_InitGeometryMode();
    }
    gRSP.flatVertex = 0;

    RDP_ProcessList(commands);

    gSP.texture.level = level;
    memcpy(gSP.segment, segment, sizeof(segment));
    if (geometryMode != G_ZBUFFER)
    {
        gSP.geometryMode = geometryMode;
        RSP_GFX_InitGeometryMode();
    }
    gRSP.flatVertex = flatVertex;
}

void RDP_TriFill(Gfx *gfx)
{
}

void RDP_TriFillZ(Gfx *gfx)
{
}

void RDP_TriTxtr(Gfx *gfx)
{
}

void RDP_TriTxtrZ(Gfx *gfx)
{
}

void RDP_TriShade(Gfx *gfx)
{
}

void RDP_TriShadeZ(Gfx *gfx)
{
}

void RDP_TriShadeTxtr(Gfx *gfx)
{
}

void RDP_TriShadeTxtrZ(Gfx *gfx)
{
}

/* Was a verbatim zlib crc32 clone - local 256-entry table, seed and result
 * complemented at the boundaries.  encoding_crc32() is that same
 * CRC-32/ISO-HDLC with the same conventions, so this forwards directly and
 * returns identical values for every seed and length. */
unsigned int ComputeCRC32(unsigned int crc, const uint8_t *buf, unsigned int len)
{
    if (buf == NULL)
        return 0L;

    return encoding_crc32(crc, buf, len);
}

Matrix matToLoad;
void LoadMatrix(uint32_t addr)
{
   unsigned i, j;
   uint8_t   *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
   const float fRecip = 1.0f / 65536.0f;

   if (addr + 64 > g_dwRamSize)
   {
      TRACE1("Mtx: Address invalid (0x%08x)", addr);
      return;
   }

   for (i = 0; i < 4; i++)
   {
      for (j = 0; j < 4; j++) 
      {
         /* a display list can give any address: read the halves bytewise */
         int16_t  hi;
         uint16_t lo;
         memcpy(&hi, rdram_u8 + ((addr+(i<<3)+(j<<1)     )^0x2), sizeof(hi));
         memcpy(&lo, rdram_u8 + ((addr+(i<<3)+(j<<1) + 32)^0x2), sizeof(lo));
         matToLoad.m[i][j] = (float)(int32_t)(((uint32_t)(uint16_t)hi << 16) | lo) * fRecip;
      }
   }
}

