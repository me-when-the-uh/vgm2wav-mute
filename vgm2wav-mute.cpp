/* vgm2wav-mute
 * Render VGM/VGZ (and other libvgm formats) to WAV, with support for
 * muting channels on a *specific instance* of a chip (e.g. the second YM2612).
 *
 * Based on vgm2wav.cpp from libvgm.
 *
 * Usage examples:
 *   vgm2wav-mute song.vgz
 *   vgm2wav-mute --mute "YM2612#1=0x0F" --mute "SN76496#0.Ch3" input.vgz out.wav
 *   vgm2wav-mute -c "YM2612#1.MuteCh0=True" -c "YM2612#1.MuteCh2=True" file.vgz
 *   vgm2wav-mute --only "K054539#0.Ch3" --only "K054539#1.Disabled=True" dual.vgz
 *   vgm2wav-mute --only "YM2612#0.Ch4" input.vgz
 *   vgm2wav-mute --only "C140#0.Ch5" --only "C352#1.Ch0,Ch1" namco.vgz
 *   vgm2wav-mute --mute "YMW258#0.Ch12" multipcm.vgz
 *
 * Need to link with: vgm-player vgm-emu vgm-utils (and zlib, iconv as needed)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

#include "player/playerbase.hpp"
#include "player/vgmplayer.hpp"
#include "player/s98player.hpp"
#include "player/droplayer.hpp"
#include "player/gymplayer.hpp"
#include "player/playera.hpp"
#include "utils/DataLoader.h"
#include "utils/FileLoader.h"
#include "emu/SoundDevs.h"
#include "emu/EmuCores.h"
#include "emu/SoundEmu.h"

#include <string>
#include <vector>
#include <cstring>
#include <cctype>
#include <map>
#include <set>

#ifdef _MSC_VER
#define strncasecmp	_strnicmp
#define snprintf	_snprintf
#endif

#define str_equals(s1,s2) (strcmp(s1,s2) == 0)
#define str_istarts(s1,s2) (strncasecmp(s1,s2,strlen(s2)) == 0)

#define BUFFER_LEN 2048

/* fade length, in seconds */
static double
fade_len = 8.0;

static unsigned int
sample_rate = 44100;

static unsigned int
bit_depth = 16;

static unsigned int
loops = 2;

/* collected mute/disable specs from command line */
static std::vector<std::string> muteSpecs;

/* collected --only specs: "keep only these channels on this instance" */
static std::vector<std::string> onlySpecs;

/* probe mode: print machine-readable device/channel info and exit (no WAV) */
static bool probe_mode = false;

/* collected --core specs: "Chip=Core" (e.g. "GameBoy=SBOY") */
static std::vector<std::string> coreSpecs;

/* vgm-specific functions */
static void
FCC2STR(char *str, UINT32 fcc);

static UINT32
STR2FCC(const char *str);

static UINT8 ChipNameToDevID(const char* name);

static void
set_core(PlayerBase *player, UINT8 devId, UINT32 coreId);

static void
dump_info(PlayerBase *player);

static void
pack_uint16le(UINT8 *d, UINT16 n);

static void
pack_uint32le(UINT8 *d, UINT32 n);

static inline void repack_int16le(UINT8 *d, const UINT8 *src);
static inline void repack_int24le(UINT8 *d, const UINT8 *src);
static inline void repack_int32le(UINT8 *d, const UINT8 *src);

static int
write_wav_header(FILE *f, unsigned int totalFrames);

static void
frames_to_little_endian(UINT8 *data, unsigned int frame_count);

static int
write_frames(FILE *f, unsigned int frame_count, UINT8 *d);

static unsigned int
scan_uint(const char *str);

static const char *
fmt_time(double ts);

static DATA_LOADER*
request_file_callback(void* userParam, PlayerBase* player, const char* fileName);

static void ApplyInstanceMutes(PlayerBase* plr, const std::vector<std::string>& specs);
static void ApplyOnlySpecs(PlayerBase* plr, const std::vector<std::string>& specs);
static void ApplyCoreSpecs(PlayerBase* plr, const std::vector<std::string>& specs);
static void probe_dump(PlayerBase* plr);

static const char *
extensible_guid_trailer= "\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71";

int main(int argc, const char *argv[]) {
    PlayerA player;
    PlayerBase* plrEngine;

    unsigned int totalFrames;
    unsigned int fadeFrames;
    unsigned int curFrames;
    const char *const *tags;
    const char *self;
    const char *c;
    const char *s;
    FILE *f;
    DATA_LOADER *loader;
    UINT8 *packed;
    double complete;
    double inc;

    fadeFrames = 0;
    complete = 0.0;
    inc = 0.0;

    self = *argv++;
    argc--;

    while(argc > 0) {
        if(str_equals(*argv,"--")) {
            argv++;
            argc--;
            break;
        }
        else if(str_istarts(*argv,"--loops")) {
            c = strchr(*argv,'=');
            if(c != NULL) {
                s = &c[1];
            } else {
                argv++;
                argc--;
                s = *argv;
            }
            loops = scan_uint(s);
            argv++;
            argc--;
        }
        else if(str_istarts(*argv,"--samplerate")) {
            c = strchr(*argv,'=');
            if(c != NULL) {
                s = &c[1];
            } else {
                argv++;
                argc--;
                s = *argv;
            }
            sample_rate = scan_uint(s);
            argv++;
            argc--;
        }
        else if(str_istarts(*argv,"--bps")) {
            c = strchr(*argv,'=');
            if(c != NULL) {
                s = &c[1];
            } else {
                argv++;
                argc--;
                s = *argv;
            }
            bit_depth = scan_uint(s);
            argv++;
            argc--;
        }
        else if(str_istarts(*argv,"--fade")) {
            c = strchr(*argv,'=');
            if(c != NULL) {
                s = &c[1];
            } else {
                argv++;
                argc--;
                s = *argv;
            }
            fade_len = strtod(s, NULL);
            argv++;
            argc--;
        }
        else if(str_istarts(*argv, "--mute") || str_istarts(*argv, "-m")) {
            c = strchr(*argv, '=');
            if (c != NULL) {
                s = &c[1];
            } else {
                argv++;
                argc--;
                s = *argv;
            }
            if (s && *s) muteSpecs.push_back(s);
            argv++;
            argc--;
        }
        else if(str_istarts(*argv, "--only") || str_istarts(*argv, "-o")) {
            c = strchr(*argv, '=');
            if (c != NULL) {
                s = &c[1];
            } else {
                argv++;
                argc--;
                s = *argv;
            }
            if (s && *s) onlySpecs.push_back(s);
            argv++;
            argc--;
        }
        else if(str_istarts(*argv, "-c") || str_istarts(*argv, "--config")) {
            c = strchr(*argv, '=');
            if (c != NULL) {
                s = &c[1];
            } else {
                argv++;
                argc--;
                s = *argv;
            }
            if (s && *s) muteSpecs.push_back(s);
            argv++;
            argc--;
        }
        else if(str_istarts(*argv, "--probe")) {
            probe_mode = true;
            argv++;
            argc--;
        }
        else if(str_istarts(*argv, "--core")) {
            c = strchr(*argv, '=');
            if (c != NULL) {
                s = &c[1];
            } else {
                argv++;
                argc--;
                s = *argv;
            }
            if (s && *s) coreSpecs.push_back(s);
            argv++;
            argc--;
        }
        else {
            break;
        }
    }

    if(loops == 0) {
        loops = 2;
    }

    if(sample_rate == 0) {
        sample_rate = 44100;
    }

    switch(bit_depth) {
        case 16: break;
        case 24: break;
        case 32: break;
        default: bit_depth = 16;
    }

    if(argc < 1) {
        fprintf(stderr,"Usage: %s [options] input.vgm|.vgz [output.wav]\n", self);
        fprintf(stderr,"If no output file is given, writes <input>.wav next to the input.\n");
        fprintf(stderr,"Available options:\n");
        fprintf(stderr,"    --samplerate n - sample rate (default: %d)\n", 44100);
        fprintf(stderr,"    --bps n        - bits per sample (default: %d)\n", 16);
        fprintf(stderr,"    --fade x       - fade out length in seconds (default: %.1f)\n", 8.0);
        fprintf(stderr,"    --loops n      - numbers of loops before fade out (default: %d)\n", 2);
        fprintf(stderr,"    --mute SPEC    - mute spec for one chip instance (repeatable)\n");
        fprintf(stderr,"    --only SPEC    - keep ONLY the specified channel(s) on the instance (mutes all others on it;\n");
        fprintf(stderr,"                     disables other instances of the same chip type). Repeatable.\n");
        fprintf(stderr,"    -c SPEC        - same as --mute (VGMPlay.ini style)\n");
        fprintf(stderr,"    --probe        - print machine-readable device/channel info and exit (no WAV written)\n");
        fprintf(stderr,"    --core SPEC    - force an emulation core, e.g. GameBoy=SBOY (chip=core, optional #inst)\n");
        fprintf(stderr,"Mute SPEC examples:\n");
        fprintf(stderr,"    YM2612#1=0x0F\n");
        fprintf(stderr,"    YM2612#1.MuteMask=0x09\n");
        fprintf(stderr,"    SN76496#0.MuteCh3=True\n");
        fprintf(stderr,"    YM2612#1.Ch0,Ch2\n");
        fprintf(stderr,"    YM2612#1.Disabled=True\n");
        fprintf(stderr,"    \"YM2612#1.MuteCh0=True\"\n");
        fprintf(stderr,"    YMW258#0.Ch5            # MultiPCM / YMW258 voice 5\n");
        fprintf(stderr,"    C140#0.Ch0,Ch1,Ch2      # Namco C140 channels\n");
        fprintf(stderr,"    C219#1.MuteMask=0xFFFF  # C219 full mute on instance 1\n");
        fprintf(stderr,"    C352#0.Ch10             # C352 channel 10\n");
        fprintf(stderr,"--only SPEC examples:\n");
        fprintf(stderr,"    --only \"K054539#0.Ch3\"     # isolate only channel 3 on first K054539\n");
        fprintf(stderr,"    --only \"C140#0.Ch7\"       # single isolated C140 voice\n");
        fprintf(stderr,"    --only YM2612#1.Ch0         # only FM ch 0 on second YM2612 (mutes ch1-5 + disables #0)\n");
        fprintf(stderr,"    --only \"Chip#N.ChX\"       # same syntax as mute, but inverts to keep-only\n");
        fprintf(stderr,"Specify \"-\" as output file to write to stdout.\n");
        return 1;
    }

    /* Determine input and smart default output name */
    const char* inPath = argv[0];
    const char* outPath = (argc >= 2) ? argv[1] : NULL;
    char defaultOut[1024];
    if (!outPath) {
        /* compute default: replace last .vgz/.vgm/.s98 etc with .wav */
        strncpy(defaultOut, inPath, sizeof(defaultOut)-1);
        defaultOut[sizeof(defaultOut)-1] = '\0';
        char *dot = strrchr(defaultOut, '.');
        if (dot) {
            /* handle .vgz -> .wav , .vgm.gz etc but simple replace from last dot */
            if (stricmp(dot, ".vgz") == 0 || stricmp(dot, ".vgm") == 0 ||
                stricmp(dot, ".s98") == 0 || stricmp(dot, ".gym") == 0 ||
                stricmp(dot, ".dro") == 0) {
                strcpy(dot, ".wav");
            } else {
                /* fallback: append .wav */
                strncat(defaultOut, ".wav", sizeof(defaultOut) - strlen(defaultOut) - 1);
            }
        } else {
            strncat(defaultOut, ".wav", sizeof(defaultOut) - strlen(defaultOut) - 1);
        }
        outPath = defaultOut;
    }

    /* if we were writing a library that uses libvgm, we'd want
     * to have way better clean-up of resources when we see an error
     * (free all our allocated memory, close files, etc).
     * Since this is just a CLI app, we can just quit and let
     * the OS handle everything. */

    /* we'll want to make sure to pack our audio samples
     * into little-endian, interleaved format.
     * If we only supported 16-bit samples this could be
     * malloc(sizeof(INT16) * 2 * BUFFER_LEN) - but in
     * this case we're using INT32 to ensure we can pack
     * 16 and 24-bit frames */
    packed = (UINT8 *)malloc(sizeof(INT32) * 2 * BUFFER_LEN);
    if(packed == NULL) {
        fprintf(stderr,"out of memory\n");
        return 1;
    }

    /* Register all player engines.
     * libvgm will automatically choose the correct one depending on the file format. */
    player.RegisterPlayerEngine(new VGMPlayer);
    player.RegisterPlayerEngine(new S98Player);
    player.RegisterPlayerEngine(new DROPlayer);
    player.RegisterPlayerEngine(new GYMPlayer);
    player.SetFileReqCallback(request_file_callback, NULL);

    /* setup the player's output parameters and allocate internal buffers */
    if (player.SetOutputSettings(sample_rate, 2, bit_depth, BUFFER_LEN)) {
        fprintf(stderr, "Unsupported sample rate / bps\n");
        return 1;
    }

    /* set playback parameters */
    {
        PlayerA::Config pCfg = player.GetConfiguration();
        pCfg.masterVol = 0x10000;	// == 1.0 == 100%
        pCfg.loopCount = loops;
        pCfg.fadeSmpls = (UINT32)(sample_rate * fade_len);
        pCfg.endSilenceSmpls = 0;
        pCfg.pbSpeed = 1.0;
        player.SetConfiguration(pCfg);
    }

    if (!probe_mode) {
        if (!strcmp(outPath, "-")) {
            f = stdout;
#ifdef _WIN32
            _setmode(_fileno(f), _O_BINARY);	// force binary output mode
#endif
        }
        else {
            f = fopen(outPath,"wb");
        }
        if(f == NULL) {
            fprintf(stderr,"unable to open output file\n");
            return 1;
        }
    }

    /* past all the boilerplate now!
     * create a FileLoader object - able to read gzip'd
     * files on-the-fly */

    loader = FileLoader_Init(inPath);
    if(loader == NULL) {
        fprintf(stderr,"failed to create FileLoader\n");
        return 1;
    }

    /* attempt to load 256 bytes, bail if not possible */
    DataLoader_SetPreloadBytes(loader,0x100);
    if(DataLoader_Load(loader)) {
        fprintf(stderr,"failed to load DataLoader\n");
        DataLoader_Deinit(loader);
        return 1;
    }

    /* associate the fileloader to the player -
     * automatically reads the rest of the file */
    if(player.LoadFile(loader)) {
        fprintf(stderr,"failed to load file\n");
        return 1;
    }
    plrEngine = player.GetPlayer();

    if (plrEngine->GetPlayerType() == FCC_VGM)
    {
        VGMPlayer* vgmplay = dynamic_cast<VGMPlayer*>(plrEngine);
        player.SetLoopCount(vgmplay->GetModifiedLoopCount(loops));
    }

    /* example for setting cores */
    /* TODO provide interface for user to specify cores
     * for devices, like:
     *   --core=ym2612=nuke ?
     *   --ym2612=nuke ?
     *   ???
     */
    /* commented-out since NUKE uses a lot of CPU */
    // set_core(plrEngine,DEVID_YM2612,FCC_NUKE);

    /* let's get some tags! just printing for now.
     * if we wanted to get *really* fancy we could add
     * an "id3 " chunk or "LIST" "INFO" chunk to the
     * wave file. */
    tags = plrEngine->GetTags();
    while(*tags) {
        fprintf(stderr,"%s: %s\n",tags[0],tags[1]);
        tags += 2;
    }

    /* need to call Start before calls like Tick2Sample or
     * checking any kind of timing info, because
     * Start updates the sample rate multiplier/divisors */
    player.Start();

    dump_info(plrEngine);

    if (probe_mode) {
        probe_dump(plrEngine);
        /* The process exits immediately after probing. Skip the full
           teardown (Stop/UnloadFile on a started-but-not-rendered device
           such as SBOY can crash); the OS reclaims resources on exit. */
        free(packed);
        return 0;
    }

    /* Force a specific emulation core for chosen devices (e.g. GameBoy=SBOY) */
    ApplyCoreSpecs(plrEngine, coreSpecs);

    /* Apply per-instance muting (the whole point of this tool) */
    ApplyOnlySpecs(plrEngine, onlySpecs);
    ApplyInstanceMutes(plrEngine, muteSpecs);

    /* libvgm uses the term "Sample" but its' really a PCM frame! */
    /* In a mono configuration, 1 frame = 1 sample, in a stereo
     * configuration, 1 frame = (left sample + right sample) */

    /* figure out how many total frames we're going to render */
    totalFrames = plrEngine->Tick2Sample(plrEngine->GetTotalPlayTicks(loops));

    /* we only want to fade if there's a looping section. Assumption is
     * if the VGM doesn't specify a loop, it's a song with an actual ending */
    if(plrEngine->GetLoopTicks() > 0) {
        totalFrames += player.GetFadeSamples();
    }

    /* Let's tell the user what we're doing */
    fprintf(stderr,"Rendering %s to %s\n", inPath, outPath);
    fprintf(stderr,"Samplerate: %u\n",sample_rate);
    fprintf(stderr,"BPS: %u\n",bit_depth);
    fprintf(stderr,"Channels: 2\n");
    fprintf(stderr,"Length: %s\n",fmt_time(plrEngine->Sample2Second(totalFrames)));

    write_wav_header(f,totalFrames);

    /* figure out an incrementor for showing a progress bar */
    inc = (double)BUFFER_LEN / totalFrames;

    /* we'll just print a '-' character each time we've hit the
     * next 10% of the file */
    fprintf(stderr,"[");
    fflush(stderr);

    while(totalFrames) {

        memset(packed,0,sizeof(INT32)     * BUFFER_LEN * 2);

        /* default to BUFFER_LEN PCM frames unless we have under BUFFER_LEN remaining */
        curFrames = (BUFFER_LEN > totalFrames ? totalFrames : BUFFER_LEN);

        player.Render(curFrames * ((bit_depth / 8) * 2),packed);

        /* convert machine-native frames into little-endian bytes */
        /* if this were a plugin in a music player, we likely wouldn't
         * want to pack into bytes like this - presumably, the host
         * application would handle converting machine-native PCM frames
         * into whatever's needed. We could have to "pack" into machine-native
         * samples, like INT16, or maybe de-interleave into separate buffers
         * for the left and right channels. */
        frames_to_little_endian(packed, curFrames);

        /* write out to disk */
        write_frames(f, curFrames, packed);

        totalFrames -= curFrames;

        /* if we've done the next 10% of rendering, update the progress bar */
        complete += inc;
        if(complete >= 0.10) {
            complete -= 0.10;
            fprintf(stderr,"-");
            fflush(stderr);
        }
    }
    fprintf(stderr,"]\n");
    player.Stop();
    player.UnloadFile();

    free(packed);
    player.UnregisterAllPlayers();
    DataLoader_Deinit(loader);
    if (f) fclose(f);

    return 0;
}

static void set_core(PlayerBase *player, UINT8 devId, UINT32 coreId) {
    PLR_DEV_OPTS devOpts;
    UINT32 id;

    /* just going to set the first instance */
    id = PLR_DEV_ID(devId,0);
    if(player->GetDeviceOptions(id,devOpts)) return;
    devOpts.emuCore[0] = coreId;
    player->SetDeviceOptions(id,devOpts);
    return;
}

static UINT32 CoreNameToFCC(const char* name)
{
    if (!name || !*name) return 0;
    char buf[8];
    size_t n = strlen(name);
    if (n > 4) n = 4;
    for (size_t i = 0; i < n; ++i) buf[i] = (char)toupper((unsigned char)name[i]);
    buf[n] = '\0';
    if (!stricmp(name, "SameBoy")) return FCC_SBOY;
    if (!stricmp(name, "MAME")) return FCC_MAME;
    if (!stricmp(name, "Nuke")) return FCC_NUKE;
    if (n == 4) return STR2FCC(buf);
    return 0;
}

static void ApplyCoreSpecs(PlayerBase* plr, const std::vector<std::string>& specs)
{
    if (specs.empty()) return;
    fprintf(stderr, "Applying %zu core spec(s)...\n", specs.size());
    for (size_t i = 0; i < specs.size(); ++i) {
        const char* spec = specs[i].c_str();
        char work[256];
        strncpy(work, spec, sizeof(work)-1);
        work[sizeof(work)-1] = '\0';

        /* spec is CHIP[#inst]=CORE ; split on '=' first */
        char* eq = strchr(work, '=');
        if (!eq) {
            fprintf(stderr, "Bad core spec (no '='): '%s'\n", spec);
            continue;
        }
        *eq = '\0';
        const char* coreName = eq + 1;        /* right side */
        char* left = work;                          /* CHIP[#inst] */

        /* optional instance after '#' */
        UINT8 inst = 0;
        char* hash = strchr(left, '#');
        if (hash) {
            *hash = '\0';
            if (*(hash + 1)) inst = (UINT8)strtoul(hash + 1, NULL, 0);
        }

        UINT8 chipType = ChipNameToDevID(left);
        if (chipType == 0xFF) {
            fprintf(stderr, "Unknown chip in core spec: '%s'\n", left);
            continue;
        }
        if (!coreName || !*coreName) {
            fprintf(stderr, "Missing core name in spec: '%s'\n", spec);
            continue;
        }
        UINT32 coreId = CoreNameToFCC(coreName);
        if (coreId == 0) {
            fprintf(stderr, "Unknown core in spec: '%s'\n", coreName);
            continue;
        }
        UINT32 devId = PLR_DEV_ID(chipType, inst);
        PLR_DEV_OPTS dopts;
        if (plr->GetDeviceOptions(devId, dopts) == 0) {
            dopts.emuCore[0] = coreId;
            plr->SetDeviceOptions(devId, dopts);
            fprintf(stderr, "Set core for %s#%u -> 0x%08X\n", left, (unsigned)inst, (unsigned)coreId);
        } else {
            fprintf(stderr, "Warning: could not set core for %s#%u (device not present?)\n", left, (unsigned)inst);
        }
    }
}

static void probe_dump(PlayerBase* plr)
{
    std::vector<PLR_DEV_INFO> devInfList;
    plr->GetSongDeviceInfo(devInfList);
    printf("PROBE count=%zu\n", devInfList.size());
    for (size_t i = 0; i < devInfList.size(); ++i) {
        const PLR_DEV_INFO& d = devInfList[i];
        const DEV_DECL* decl = d.devDecl;
        const char* devName = "(unknown)";
        UINT16 chCount = 0;
        const char** chNames = NULL;
        if (decl) {
            if (decl->name) devName = decl->name(d.devCfg);
            if (decl->channelCount) chCount = decl->channelCount(d.devCfg);
            if (decl->channelNames) chNames = decl->channelNames(d.devCfg);
        }
        char coreStr[5];
        FCC2STR(coreStr, d.core);
        printf("PROBE dev=%zu type=0x%02X name=\"%s\" inst=%u ch=%u core=%s",
               i, (unsigned)d.type, devName, (unsigned)d.instance, (unsigned)chCount, coreStr);
        if (chNames && chCount > 0) {
            printf(" names=");
            for (UINT16 c = 0; c < chCount; ++c) {
                if (c) printf(",");
                printf("\"%s\"", (chNames[c]) ? chNames[c] : "");
            }
        }
        printf("\n");
    }
}

static void dump_info(PlayerBase *player) {
    std::vector<PLR_DEV_INFO> devInfList;
    PLR_SONG_INFO songInfo;
    const DEV_DEF* const* devDefList;
    UINT32 i;
    char str[5];

    fprintf(stderr,"PlayerName: %s\n",player->GetPlayerName());
    player->GetSongInfo(songInfo);
    player->GetSongDeviceInfo(devInfList);

    FCC2STR(str,songInfo.format);
    fprintf(stderr,"SongInfo: %s v%X.%X, Rate %u/%u, Len %u, Loop at %d, devices: %u\n",
      str,
      songInfo.fileVerMaj,
      songInfo.fileVerMin,
      songInfo.tickRateMul,
      songInfo.tickRateDiv,
      songInfo.songLen,
      songInfo.loopTick,
      songInfo.deviceCnt);

    for(i=0;i<devInfList.size();i++) {
        FCC2STR(str,devInfList[i].core);
        fprintf(stderr,"  Dev %d: Type 0x%02X #%d, Core %s, Clock %u, Rate %u, Volume 0x%X\n",
          devInfList[i].id,
          devInfList[i].type,
          (INT8)devInfList[i].instance,
          str,
          devInfList[i].devCfg->clock,
          devInfList[i].smplRate,
          devInfList[i].volume);
        devDefList = SndEmu_GetDevDefList(devInfList[i].type);
        fprintf(stderr,"    Cores:");
        while(*devDefList) {
            FCC2STR(str,(*devDefList)->coreID);
            fprintf(stderr," %s",str);
            devDefList++;
        }
        fprintf(stderr,"\n");

    }
    fprintf(stderr,"\n");
}

static const char *
fmt_time(double sec) {
    static char ts[256];
    unsigned int i_sec;
    unsigned int i_min;
    unsigned int i_hour;

    ts[0] = '\0';

    i_sec = (unsigned int)sec;
    i_min = i_sec / 60;
    i_sec = i_sec % 60;
    i_hour = i_min / 60;
    i_min = i_min % 60;

    if(i_hour > 0) {
        snprintf(ts,4,"%02u:",i_hour % 100);
    }
    if(i_min > 0) {
        snprintf(&ts[strlen(ts)],4,"%02u:",i_min);
    }
    snprintf(&ts[strlen(ts)],7,"%02u.%03u",i_sec, (unsigned int)((sec - (unsigned int)sec) * 1000));

    return (const char *)ts;
}

static DATA_LOADER*
request_file_callback(void* userParam, PlayerBase* player, const char* fileName) {
    DATA_LOADER* loader = FileLoader_Init(fileName);
    UINT8 retVal;

    if (loader == NULL) {
        return NULL;
    }
    retVal = DataLoader_Load(loader);
    if (! retVal) {
        return loader;
    }
    DataLoader_Deinit(loader);
    return NULL;
}

static void FCC2STR(char *str, UINT32 fcc) {
    str[4] = '\0';
    str[0] = (char)((fcc >> 24) & 0xFF);
    str[1] = (char)((fcc >> 16) & 0xFF);
    str[2] = (char)((fcc >>  8) & 0xFF);
    str[3] = (char)((fcc >>  0) & 0xFF);
}

static UINT32 STR2FCC(const char *str) {
    UINT32 fcc = 0;
    fcc += (UINT8)str[0] << 24;
    fcc += (UINT8)str[1] << 16;
    fcc += (UINT8)str[2] << 8;
    fcc += (UINT8)str[3];
    return fcc;
}

static inline void repack_int16le(UINT8 *d, const UINT8 *src) {
#ifdef VGM_BIG_ENDIAN
    UINT8 tmp[2];
    memcpy(tmp,src,2);
    d[0] = tmp[1];
    d[1] = tmp[0];
#endif
}

static inline void repack_int24le(UINT8 *d, const UINT8 *src) {
#ifdef VGM_BIG_ENDIAN
    UINT8 tmp[3];
    memcpy(tmp,src,3);
    d[0] = tmp[2];
    d[1] = tmp[1];
    d[2] = tmp[0];
#endif
}

static inline void repack_int32le(UINT8 *d, const UINT8 *src) {
#ifdef VGM_BIG_ENDIAN
    UINT8 tmp[4];
    memcpy(tmp,src,4);
    d[0] = tmp[3];
    d[1] = tmp[2];
    d[2] = tmp[1];
    d[3] = tmp[0];
#endif
}

static void pack_uint16le(UINT8 *d, UINT16 n) {
    d[0] = (UINT8)((UINT16) n      );
    d[1] = (UINT8)((UINT16) n >> 8 );
}

static void pack_uint32le(UINT8 *d, UINT32 n) {
    d[0] = (UINT8)(n      );
    d[1] = (UINT8)(n >> 8 );
    d[2] = (UINT8)(n >> 16);
    d[3] = (UINT8)(n >> 24);
}

static int write_wav_header(FILE *f, unsigned int totalFrames) {
    unsigned int dataSize = totalFrames * (bit_depth / 8) * 2;
    UINT8 tmp[4];
    if(fwrite("RIFF",1,4,f) != 4) return 0;
    pack_uint32le(tmp, 4 + ( 8 + dataSize ) + (8 + 40) );
    if(fwrite(tmp,1,4,f) != 4) return 0;

    if(fwrite("WAVE",1,4,f) != 4) return 0;
    if(fwrite("fmt ",1,4,f) != 4) return 0;

    /* fmtSize
     * 16 = standard wave
     * 40 = extensible
     */
    pack_uint32le(tmp,40);
    if(fwrite(tmp,1,4,f) != 4) return 0;

    /* audioFormat:
     * 1 = PCM
     * 3 = float
     * 6 = alaw
     * 7 = ulaw
     * 0xfffe = extensible */
    pack_uint16le(tmp,0xFFFE);
    if(fwrite(tmp,1,2,f) != 2) return 0;

    /* numChannels */
    pack_uint16le(tmp,2);
    if(fwrite(tmp,1,2,f) != 2) return 0;

    /* sampleRate */
    pack_uint32le(tmp,sample_rate);
    if(fwrite(tmp,1,4,f) != 4) return 0;

    /* dataRate (bytes per second) */
    pack_uint32le(tmp,sample_rate * 2 * (bit_depth / 8));
    if(fwrite(tmp,1,4,f) != 4) return 0;

    /* block alignment (channels * sample size) */
    pack_uint16le(tmp,2 * (bit_depth / 8));
    if(fwrite(tmp,1,2,f) != 2) return 0;

    /* bits per sample */
    pack_uint16le(tmp,bit_depth);
    if(fwrite(tmp,1,2,f) != 2) return 0;

    /* size of extended header */
    pack_uint16le(tmp,22);
    if(fwrite(tmp,1,2,f) != 2) return 0;

    /* number of "valid" bits per sample? */
    pack_uint16le(tmp,bit_depth);
    if(fwrite(tmp,1,2,f) != 2) return 0;

    /* speaker position mask */
    /* 3 = normal stereo */
    pack_uint32le(tmp,3);
    if(fwrite(tmp,1,4,f) != 4) return 0;

    /* subformatcode - same as above audioFormat */
    pack_uint16le(tmp,1);
    if(fwrite(tmp,1,2,f) != 2) return 0;

    /* rest of the GUID */
    if(fwrite(extensible_guid_trailer,1,14,f) != 14) return 0;

    if(fwrite("data",1,4,f) != 4) return 0;

    pack_uint32le(tmp,dataSize);
    if(fwrite(tmp,1,4,f) != 4) return 0;

    return 1;
}

static void frames_to_little_endian(UINT8 *data, unsigned int frame_count) {
    unsigned int i = 0;
    while(i<frame_count) {
        switch(bit_depth) {
            case 32: {
                repack_int32le(&data[0], &data[0]);
                repack_int32le(&data[4], &data[4]);
                break;
            }
            case 24: {
                repack_int24le(&data[0], &data[0]);
                repack_int24le(&data[3], &data[3]);
                break;
            }
            default: /* 16 */ {
                repack_int16le(&data[0], &data[0]);
                repack_int16le(&data[2], &data[2]);
                break;
            }

        }
        i++;
        data += ((bit_depth / 8) * 2);
    }
}

static int write_frames(FILE *f, unsigned int frame_count, UINT8 *d) {
    return fwrite(d,(bit_depth / 8) * 2,frame_count,f) == frame_count;
}


static unsigned int scan_uint(const char *str) {
    const char *s = str;
    unsigned int num = 0;
    while(*s) {
        if(*s < 48 || *s > 57) break;
        num *= 10;
        num += (*s - 48);
        s++;
    }

    return num;
}

/* --- per-instance mute support --- */

static UINT8 ChipNameToDevID(const char* name)
{
	if (!name || !*name) return 0xFF;
	/* common names used in VGMs / VGMPlay / libvgm (all chips) */
	if (!stricmp(name, "SN76496") || !stricmp(name, "SN76489") || !stricmp(name, "SN76489A") ||
	    !stricmp(name, "PSG") || !stricmp(name, "T6W28") || !stricmp(name, "SEGAPSG"))
		return DEVID_SN76496;
	if (!stricmp(name, "YM2413") || !stricmp(name, "OPLL") || !stricmp(name, "VRC7"))
		return DEVID_YM2413;
	if (!stricmp(name, "YM2612") || !stricmp(name, "2612") ||
	    !stricmp(name, "YM3438") || !stricmp(name, "OPN2"))
		return DEVID_YM2612;
	if (!stricmp(name, "YM2151") || !stricmp(name, "OPM"))
		return DEVID_YM2151;
	if (!stricmp(name, "SegaPCM") || !stricmp(name, "SEGAPCM"))
		return DEVID_SEGAPCM;
	if (!stricmp(name, "RF5C68") || !stricmp(name, "RF5C164") || !stricmp(name, "RF5C105"))
		return DEVID_RF5C68;
	if (!stricmp(name, "YM2203") || !stricmp(name, "OPN"))
		return DEVID_YM2203;
	if (!stricmp(name, "YM2608") || !stricmp(name, "YMF288"))
		return DEVID_YM2608;
	if (!stricmp(name, "YM2610") || !stricmp(name, "YM2610B"))
		return DEVID_YM2610;
	if (!stricmp(name, "YM3812") || !stricmp(name, "OPL2") || !stricmp(name, "ADLIB"))
		return DEVID_YM3812;
	if (!stricmp(name, "YM3526"))
		return DEVID_YM3526;
	if (!stricmp(name, "Y8950"))
		return DEVID_Y8950;
	if (!stricmp(name, "YMF262") || !stricmp(name, "OPL3"))
		return DEVID_YMF262;
	if (!stricmp(name, "YMF278B") || !stricmp(name, "OPL4"))
		return DEVID_YMF278B;
	if (!stricmp(name, "YMF271"))
		return DEVID_YMF271;
	if (!stricmp(name, "YMZ280B"))
		return DEVID_YMZ280B;
	if (!stricmp(name, "PWM") || !stricmp(name, "32X") || !stricmp(name, "32XPWM"))
		return DEVID_32X_PWM;
	if (!stricmp(name, "AY8910") || !stricmp(name, "AY8912") || !stricmp(name, "AY8913") ||
	    !stricmp(name, "AY") || !stricmp(name, "YM2149") || !stricmp(name, "YM3439"))
		return DEVID_AY8910;
	if (!stricmp(name, "GameBoy") || !stricmp(name, "GBDMG") || !stricmp(name, "DMG") || !stricmp(name, "GB"))
		return DEVID_GB_DMG;
	if (!stricmp(name, "NES") || !stricmp(name, "NESAPU") || !stricmp(name, "APU") || !stricmp(name, "RP2A03"))
		return DEVID_NES_APU;
	if (!stricmp(name, "YMW258") || !stricmp(name, "MultiPCM") || !stricmp(name, "MULTIPCM"))
		return DEVID_YMW258;
	if (!stricmp(name, "uPD7759") || !stricmp(name, "UPD7759"))
		return DEVID_uPD7759;
	if (!stricmp(name, "MSM6258") || !stricmp(name, "OKIM6258"))
		return DEVID_MSM6258;
	if (!stricmp(name, "MSM6295") || !stricmp(name, "OKIM6295"))
		return DEVID_MSM6295;
	if (!stricmp(name, "K051649") || !stricmp(name, "SCC1") || !stricmp(name, "SCC") || !stricmp(name, "K052539"))
		return DEVID_K051649;
	if (!stricmp(name, "K054539"))
		return DEVID_K054539;
	if (!stricmp(name, "C6280") || !stricmp(name, "HuC6280"))
		return DEVID_C6280;
	if (!stricmp(name, "C140"))
		return DEVID_C140;
	if (!stricmp(name, "C219"))
		return DEVID_C219;
	if (!stricmp(name, "K053260"))
		return DEVID_K053260;
	if (!stricmp(name, "POKEY") || !stricmp(name, "Pokey"))
		return DEVID_POKEY;
	if (!stricmp(name, "QSOUND") || !stricmp(name, "QSound"))
		return DEVID_QSOUND;
	if (!stricmp(name, "SCSP") || !stricmp(name, "YMF292"))
		return DEVID_SCSP;
	if (!stricmp(name, "WSwan") || !stricmp(name, "WSWAN") || !stricmp(name, "WonderSwan") || !stricmp(name, "WS"))
		return DEVID_WSWAN;
	if (!stricmp(name, "VSU") || !stricmp(name, "VBOY_VSU") || !stricmp(name, "VirtualBoy"))
		return DEVID_VBOY_VSU;
	if (!stricmp(name, "SAA1099"))
		return DEVID_SAA1099;
	if (!stricmp(name, "ES5503"))
		return DEVID_ES5503;
	if (!stricmp(name, "ES5506") || !stricmp(name, "ES5505"))
		return DEVID_ES5506;
	if (!stricmp(name, "X1-010") || !stricmp(name, "X1_010") || !stricmp(name, "X1010"))
		return DEVID_X1_010;
	if (!stricmp(name, "C352"))
		return DEVID_C352;
	if (!stricmp(name, "GA20"))
		return DEVID_GA20;
	if (!stricmp(name, "Mikey") || !stricmp(name, "MIKEY"))
		return DEVID_MIKEY;
	if (!stricmp(name, "K007232"))
		return DEVID_K007232;
	if (!stricmp(name, "K005289"))
		return DEVID_K005289;
	if (!stricmp(name, "MSM5205") || !stricmp(name, "MSM6585"))
		return DEVID_MSM5205;
	if (!stricmp(name, "MSM5232"))
		return DEVID_MSM5232;
	if (!stricmp(name, "BSMT2000"))
		return DEVID_BSMT2000;
	if (!stricmp(name, "ICS2115"))
		return DEVID_ICS2115;
	if (!stricmp(name, "YM2414") || !stricmp(name, "OPZ"))
		return DEVID_YM2414;
	/* numeric ID fallback e.g. "2#1" for YM2612 or "0x1C#0" for C140 */
	char* endp = NULL;
	long v = strtol(name, &endp, 0);
	if (endp != name && v >= 0 && v <= 0xFF)
		return (UINT8)v;
	return 0xFF;
}

/* Parsed result from a mute/--only spec string. */
struct ParsedMuteSpec {
	UINT8 chipType;
	UINT8 inst;
	UINT32 channels;   /* bits set = channels mentioned in spec (to-mute for --mute, to-KEEP for --only) */
	bool disable;
	bool hasChannels;  /* whether a channel list or numeric mask was provided */
	bool valid;
	char chipName[32]; /* for nicer error messages, e.g. "K054539" */
};

/* Parse a mute spec string into struct. Does NOT apply.
 * Reused by --mute and --only.
 */
static ParsedMuteSpec ParseMuteSpecString(const char* spec)
{
	ParsedMuteSpec res = {0xFF, 0, 0, false, false, false, {0}};
	if (!spec || !*spec) return res;

	char work[256];
	strncpy(work, spec, sizeof(work)-1);
	work[sizeof(work)-1] = '\0';

	/* trim */
	char* start = work;
	while (*start && isspace((unsigned char)*start)) start++;
	char* end = start + strlen(start);
	while (end > start && isspace((unsigned char)*(end-1))) *--end = '\0';
	if (!*start) return res;

	/* split chip#inst part */
	char* hash = strchr(start, '#');
	UINT8 inst = 0;
	char* afterInst = NULL;
	if (hash) {
		*hash = '\0';
		afterInst = hash + 1;
	} else {
		afterInst = start;
	}

	/* save (now truncated) chip name for messages, e.g. "K054539" */
	strncpy(res.chipName, start, sizeof(res.chipName)-1);
	res.chipName[sizeof(res.chipName)-1] = '\0';

	UINT8 chipType = ChipNameToDevID(start);
	if (chipType == 0xFF) {
		fprintf(stderr, "Unknown chip in mute spec: '%s'\n", start);
		return res;
	}
	res.chipType = chipType;

	if (afterInst && *afterInst) {
		inst = (UINT8)strtoul(afterInst, &afterInst, 0);
		while (*afterInst == '.' || *afterInst == '=') afterInst++;
	}
	res.inst = inst;

	/* now find key or value */
	char* key = NULL;
	char* valStr = NULL;
	char* p = afterInst ? afterInst : "";
	char* eq = strchr(p, '=');
	if (eq) {
		*eq = '\0';
		key = p;
		valStr = eq + 1;
	} else {
		key = p;
		valStr = "1";
	}

	if (key) {
		while (*key && (isspace((unsigned char)*key) || *key == '.')) key++;
	}

	UINT32 mask = 0;
	bool disable = false;
	bool explicitMask = false;

	if (key && *key) {
		char keyL[64];
		strncpy(keyL, key, sizeof(keyL)-1); keyL[sizeof(keyL)-1]=0;
		for (char* k = keyL; *k; ++k) *k = (char)tolower((unsigned char)*k);

		if (strstr(keyL, "disable") != NULL) {
			disable = (valStr && (stricmp(valStr,"true")==0 || stricmp(valStr,"1")==0 || *valStr!='0'));
		}
		else if (strstr(keyL, "mutemask") != NULL || strcmp(keyL, "") == 0) {
			mask = (UINT32)strtoul(valStr ? valStr : key, NULL, 0);
			explicitMask = true;
		}
		else if (strstr(keyL, "mutech") != NULL || strstr(keyL, "ch") != NULL || strchr(keyL, ',')) {
			char listbuf[128] = {0};
			if (key && (strchr(key, ',') || strstr(keyL, "ch"))) {
				strncpy(listbuf, key, sizeof(listbuf)-1);
			} else if (valStr && (strchr(valStr, ',') || strstr(valStr, "ch"))) {
				strncpy(listbuf, valStr, sizeof(listbuf)-1);
			} else if (key && *key) {
				strncpy(listbuf, key, sizeof(listbuf)-1);
			} else if (valStr) {
				strncpy(listbuf, valStr, sizeof(listbuf)-1);
			}
			listbuf[sizeof(listbuf)-1] = 0;

			char* tok = strtok(listbuf, ",");
			while (tok) {
				while (*tok && !isdigit((unsigned char)*tok)) tok++;
				if (*tok) {
					int ch = atoi(tok);
					if (ch >= 0 && ch < 32) mask |= (1U << ch);
				}
				tok = strtok(NULL, ",");
			}
			explicitMask = true;
		}
		else if (strchr(key, ',') || isdigit((unsigned char)*key)) {
			mask = (UINT32)strtoul(key, NULL, 0);
			explicitMask = (mask != 0) || (*key == '0');
		}
	}

	if (valStr && !explicitMask && !disable) {
		if (strchr(valStr, 'x') || strchr(valStr,'X') || isdigit((unsigned char)*valStr)) {
			UINT32 v = (UINT32)strtoul(valStr, NULL, 0);
			if (v != 0 || *valStr == '0') {
				mask = v;
				explicitMask = true;
			}
		}
	}

	res.channels = mask;
	res.disable = disable;
	res.hasChannels = explicitMask || (mask != 0);
	res.valid = true;
	return res;
}

/* Parse one mute spec and apply it.
 * Supported forms (case-insensitive chip names):
 *   YM2612#1=0x0F
 *   YM2612#1.MuteMask=0x0F
 *   SN76496#0.MuteCh3=True
 *   YM2612#1.Ch0,Ch2,Ch5
 *   "YM2612#1.MuteCh0=True"
 *   YM2612#1.Disabled=True
 *   YM2612#1=3          (mask)
 */
static void ParseAndApplyOneMute(PlayerBase* plr, const char* spec)
{
	ParsedMuteSpec ps = ParseMuteSpecString(spec);
	if (!ps.valid) return;

	/* Apply as "mute these" */
	UINT32 devId = PLR_DEV_ID(ps.chipType, ps.inst);
	PLR_MUTE_OPTS mo = {0, {0,0}};
	mo.disable = ps.disable ? 0x01 : 0x00;
	mo.chnMute[0] = ps.channels;

	UINT8 ret = plr->SetDeviceMuting(devId, mo);
	if (ret) {
		/* try via options as fallback */
		PLR_DEV_OPTS dopts;
		if (plr->GetDeviceOptions(devId, dopts) == 0) {
			dopts.muteOpts.disable = mo.disable;
			dopts.muteOpts.chnMute[0] = mo.chnMute[0];
			plr->SetDeviceOptions(devId, dopts);
		} else {
			fprintf(stderr, "Warning: could not apply mute for %s#%u (chip not present?)\n",
				ps.chipName, ps.inst);
		}
	} else {
		fprintf(stderr, "Applied to %s#%u: mask=0x%X disable=%u\n",
			ps.chipName, ps.inst, (unsigned)ps.channels, (unsigned)mo.disable);
	}
}

static void ApplyInstanceMutes(PlayerBase* plr, const std::vector<std::string>& specs)
{
	if (specs.empty()) return;

	fprintf(stderr, "Applying %zu mute spec(s)...\n", specs.size());
	for (size_t i = 0; i < specs.size(); ++i) {
		ParseAndApplyOneMute(plr, specs[i].c_str());
	}
}

/* Apply --only specs:
 * For each, keep ONLY the listed channels on that (chip#inst), mute all other channels (0..31) on it.
 * Also disables any *other* instances of the same chip type (so only the chosen instance's chosen channel(s) play).
 * This lets you do e.g. --only "K054539#0.Ch3" to rip a single isolated channel.
 */
static void ApplyOnlySpecs(PlayerBase* plr, const std::vector<std::string>& specs)
{
	if (specs.empty()) return;

	fprintf(stderr, "Applying %zu --only spec(s)...\n", specs.size());

	std::vector<PLR_DEV_INFO> devInfList;
	plr->GetSongDeviceInfo(devInfList);

	/* Track which (chipType) instances were explicitly targeted by --only so we can disable siblings */
	std::map<UINT8, std::set<UINT8>> targeted;

	for (size_t i = 0; i < specs.size(); ++i) {
		ParsedMuteSpec ps = ParseMuteSpecString(specs[i].c_str());
		if (!ps.valid || ps.chipType == 0xFF) {
			continue;  /* error already printed inside parser */
		}

		/* channels field here means "KEEP these" */
		UINT32 keep = ps.channels;
		UINT32 muteMask = ~keep;  /* mute everything else (high bits harmless for chips with <32 ch) */

		/* If the spec used Disabled= somehow in only, respect but typically --only is for channels */
		bool wantDisable = ps.disable;

		UINT32 devId = PLR_DEV_ID(ps.chipType, ps.inst);
		PLR_MUTE_OPTS mo = {0, {0,0}};
		mo.disable = wantDisable ? 0x01 : 0x00;
		mo.chnMute[0] = muteMask;

		UINT8 ret = plr->SetDeviceMuting(devId, mo);
		if (ret) {
			PLR_DEV_OPTS dopts;
			if (plr->GetDeviceOptions(devId, dopts) == 0) {
				dopts.muteOpts.disable = mo.disable;
				dopts.muteOpts.chnMute[0] = muteMask;
				plr->SetDeviceOptions(devId, dopts);
			} else {
				fprintf(stderr, "Warning: could not apply --only for %s#%u (chip not present?)\n",
					ps.chipName, ps.inst);
				continue;
			}
		}

		if (wantDisable) {
			fprintf(stderr, "Applied --only (disabled) to %s#%u\n", ps.chipName, ps.inst);
		} else {
			fprintf(stderr, "Applied --only to %s#%u: keepMask=0x%X (muted others=0x%X)\n",
				ps.chipName, ps.inst, (unsigned)keep, (unsigned)muteMask);
		}

		targeted[ps.chipType].insert(ps.inst);
	}

	/* For each chip that had an --only, disable all non-targeted instances of it */
	for (auto& kv : targeted) {
		UINT8 ctype = kv.first;
		const std::set<UINT8>& keepInsts = kv.second;

		for (size_t d = 0; d < devInfList.size(); ++d) {
			if (devInfList[d].type == ctype) {
				UINT8 inst = devInfList[d].instance;
				if (keepInsts.find(inst) == keepInsts.end()) {
					UINT32 did = PLR_DEV_ID(ctype, inst);
					PLR_MUTE_OPTS mo = {0, {0,0}};
					mo.disable = 1;
					mo.chnMute[0] = 0xFFFFFFFFU;
					if (plr->SetDeviceMuting(did, mo)) {
						PLR_DEV_OPTS dopts;
						if (plr->GetDeviceOptions(did, dopts) == 0) {
							dopts.muteOpts.disable = 1;
							dopts.muteOpts.chnMute[0] = 0xFFFFFFFFU;
							plr->SetDeviceOptions(did, dopts);
						}
					}
					fprintf(stderr, "Disabled sibling instance #%u of chip type 0x%02X (due to --only)\n",
						(unsigned)inst, (unsigned)ctype);
				}
			}
		}
	}
}
