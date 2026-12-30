/* test_gliden64_config -- GLideN64's settings for a game, and the core options.
 *
 * A game is found among the built-in settings by its name: in any case, what is no
 * letter or digit written %20 and so on, a Japanese one by a checksum of its bytes.
 * Every setting that a game has there is one that is applied, and they go before the
 * core options, after them or not at all.
 *
 *   ./test_gliden64_config
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <streams/file_stream.h>

#include "Types.h"
#include "Config.h"
#include "RSP.h"
#include "PluginAPI.h"
#include "mupenplus/GLideN64.custom.ini.h"

RSPInfo RSP;

u32 bilinearMode, EnableHWLighting, CorrectTexrectCoords, enableNativeResTexrects, enableLegacyBlending;
u32 EnableCopyColorToRDRAM, EnableCopyColorFromRDRAM, EnableCopyDepthToRDRAM, AspectRatio, txFilterMode;
u32 txEnhancementMode, txHiresEnable, txHiresFullAlphaChannel, txFilterIgnoreBG, EnableFXAA, MultiSampling;
u32 EnableFragmentDepthWrite, EnableShadersStorage, EnableTextureCache, EnableFBEmulation, EnableLODEmulation;
u32 BackgroundMode, EnableHiResAltCRC, EnableTxCacheCompression, EnableNativeResFactor, EnableN64DepthCompare;
u32 EnableCopyAuxToRDRAM, GLideN64IniBehaviour, EnableOverscan, OverscanTop, OverscanLeft, OverscanRight;
u32 OverscanBottom, VRMode;
float VRSeparation, VRDepthBoost, VRImmersiveDistance, VRImmersiveWorldScale, VRImmersiveHudScale;

const char *ConfigGetSharedDataFilepath(const char *filename)
{
	(void)filename;
	return NULL; /* no file of the user's */
}

RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{
	(void)path; (void)mode; (void)hints;
	return NULL;
}

char *filestream_gets(RFILE *stream, char *s, size_t len)
{
	(void)stream; (void)s; (void)len;
	return NULL;
}

void gli_api_user_data_path(char * _strPath, size_t _size) { if (_size) _strPath[0] = 0; }
void gli_api_user_cache_path(char * _strPath, size_t _size) { if (_size) _strPath[0] = 0; }

int filestream_close(RFILE *stream)
{
	(void)stream;
	return 0;
}

/* the core's, but for its comments and blanks at a line's ends, of which there are none */
typedef enum { INI_BLANK, INI_COMMENT, INI_SECTION, INI_PROPERTY, INI_TRASH } ini_line_type;
typedef struct _ini_line { ini_line_type type; char *name; char *value; } ini_line;
ini_line ini_parse_line(char **lineptr);
ini_line ini_parse_line(char **lineptr)
{
	char *line = *lineptr, *equal = strchr(line, '=');
	ini_line l;
	l.type = INI_BLANK;
	l.name = l.value = NULL;
	if (line[0] == '[') {
		line[strlen(line) - 1] = '\0';
		l.type = INI_SECTION;
		l.name = line + 1;
	} else if (equal != NULL) {
		*equal = '\0';
		l.type = INI_PROPERTY;
		l.name = line;
		l.value = equal + 1;
	}
	return l;
}

static int failures;

static void check(int _ok, const char *_what)
{
	if (!_ok) {
		printf("FAIL: %s\n", _what);
		failures++;
	}
}

static void load(const char *_rom)
{
	memset(RSP.romname, 0, sizeof(RSP.romname));
	strncpy(RSP.romname, _rom, sizeof(RSP.romname) - 1);
	Config_LoadConfig();
}

int main(void)
{
	size_t i, sections = 0;

	GLideN64IniBehaviour = 0;
	load("no such game");
	check(config.graphics2D.enableNativeResTexrects == 0 && config.texture.enableHalosRemoval == 0
		&& config.frameBufferEmulation.forceDepthBufferClear == 0, "none of its own");

	load("PUZZLE LEAGUE N64");
	check(config.texture.enableHalosRemoval == 1, "Pokemon Puzzle League: halos removed");
	load("no such game");
	check(config.texture.enableHalosRemoval == 0, "the next game: not");

	/* Extreme-G XG2 (J): [208E05CD] */
	EnableN64DepthCompare = 2;
	load("\xb4\xb8\xbd\xc4\xd8\xb0\xd1\x47\x32");
	check(config.frameBufferEmulation.N64DepthCompare == 1, "a Japanese name by its checksum");
	load("\xb4\xb8\xbd\xc4\xd8\xb0\xd1\x47\x33");
	check(config.frameBufferEmulation.N64DepthCompare == 2, "another: not");
	EnableN64DepthCompare = 0;

	/* one name that has a space and an ampersand, and one in small letters */
	EnableCopyColorToRDRAM = 77;
	load("POKEMON STADIUM G&S");
	check(config.frameBufferEmulation.copyToRDRAM == 0, "an ampersand");
	load("Pokemon Stadium G&S");
	check(config.frameBufferEmulation.copyToRDRAM == 0, "in any case");
	load("POKEMON STADIUM G&");
	check(config.frameBufferEmulation.copyToRDRAM == 77, "the start of one: not");
	load("POKEMON STADIUM G&SS");
	check(config.frameBufferEmulation.copyToRDRAM == 77, "more than one: not");
	EnableCopyColorToRDRAM = 0;

	load("POKEMON SNAP");
	check(config.generalEmulation.rdramImageDitheringMode == bdmBayer, "Pokemon Snap: pictures dithered in RDRAM");
	load("TEST");
	check(config.generalEmulation.rdramImageDitheringMode == bdmDisable, "Mario Artist: not");

	/* before the options, after them, not at all */
	enableNativeResTexrects = 2;
	GLideN64IniBehaviour = 0;
	load("MARIOKART64");
	check(config.graphics2D.enableNativeResTexrects == 1, "late: the game's");
	check(config.graphics2D.enableTexCoordBounds == 1, "and what has no option");
	GLideN64IniBehaviour = 1;
	load("MARIOKART64");
	check(config.graphics2D.enableNativeResTexrects == 2, "early: the option's");
	load("PUZZLE LEAGUE N64");
	check(config.texture.enableHalosRemoval == 1, "early, and there is no option: the game's");
	GLideN64IniBehaviour = (u32)-1;
	load("PUZZLE LEAGUE N64");
	check(config.texture.enableHalosRemoval == 0, "off: none");

	for (i = 0; i < sizeof(customini) / sizeof(customini[0]); ++i)
		sections += customini[i][0] == '[';
	check(sections > 60, "the settings are there");

	if (failures == 0)
		printf("GLideN64 settings: ok\n");
	return failures != 0;
}
