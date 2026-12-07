/**
 * @file    config.c
 *
 * Settings: one flat table of documented key = value pairs.
 *
 * Design: every tunable lives in the `items` table together with its default
 * and a one-line help text.  That single table drives three things - lookups,
 * `cursespp config` (which prints a fully commented config file) and the F2
 * setup screen - so documentation can never drift from the code.
 *
 * Values are layered, later layers winning:
 *
 * @verbatim
 *     built-in default  <  ~/.config/cursespp/config  <  ./cursespp.conf
 *                       <  environment CURSESPP_<KEY>  <  "% set key = value"
 *                                                          in a lecture header
 * @endverbatim
 *
 * The environment layer makes one-off experiments easy
 * (`CURSESPP_TTS_ENGINE=espeak cursespp build x.slides`), and the lecture layer
 * lets a course carry its own voice.  Values are always strings; cfg_int /
 * cfg_bool interpret them on demand.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "common.h"
#include "config.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct
{
    const char *key;
    const char *def;
    const char *help;
    char *val;
} CfgItem;

static CfgItem items[] = {
    /* ---- speech ---- */
    {"tts_engine", "auto",
     "espeak | piper | api | cmd | none | auto (auto = api if api_key set, else piper, else "
     "espeak)",
     0},
    {"espeak_bin", "espeak-ng", "espeak-ng or espeak binary", 0},
    {"espeak_voice", "en-us", "espeak voice (espeak-ng --voices)", 0},
    {"espeak_speed", "160", "words per minute", 0},
    {"piper_bin", "piper", "piper neural TTS binary (github.com/rhasspy/piper)", 0},
    {"piper_model", "~/.local/share/piper/en_US-lessac-medium.onnx", "piper voice model (.onnx)",
     0},
    {"tts_cmd", "",
     "custom TTS command; {in}=text file, {out}=wav file. e.g. flite -f {in} -o {out}", 0},
    {"api_base", "http://localhost:8880/v1",
     "OpenAI-compatible speech server: Kokoro-FastAPI (local), https://api.openai.com/v1, "
     "https://api.deepinfra.com/v1",
     0},
    {"api_key_env", "TTS_API_KEY", "name of the environment variable holding the speech API key",
     0},
    {"api_model", "kokoro", "speech model: kokoro, tts-1, gpt-4o-mini-tts, hexgrad/Kokoro-82M ...",
     0},
    {"api_voice", "af_bella", "voice name: af_bella, am_adam (Kokoro); alloy, nova (OpenAI) ...",
     0},
    {"api_instructions", "", "speaking style for instruction-following TTS (gpt-4o-mini-tts)", 0},
    {"api_chunk", "3000", "max characters per speech request (long text is split)", 0},
    /* ---- LLM narration ---- */
    {"llm_base", "https://api.deepinfra.com/v1/openai",
     "OpenAI-compatible chat endpoint (DeepInfra, OpenAI, llama.cpp server, Ollama /v1 ...)", 0},
    {"llm_key_env", "DEEPINFRA_API_KEY", "environment variable holding the LLM API key", 0},
    {"llm_model", "deepseek-ai/DeepSeek-V3", "chat model used to write slide narration", 0},
    {"llm_temperature", "0.5", "sampling temperature", 0},
    {"llm_words", "90", "target narration length per slide, in words", 0},
    {"llm_system",
     "You are an engaging university lecturer recording narration for a slide. Write only the "
     "words to be spoken aloud: plain sentences, no markdown, no lists, no stage directions, "
     "no greeting unless it is the first slide. Read equations naturally in words. Explain, do "
     "not just repeat the slide.",
     "system prompt for narration", 0},
    /* ---- audio ---- */
    {"audio_format", "mp3",
     "mp3 | opus | ogg | wav  (opus stays clear at low bitrates: try audio_bitrate = 24k)", 0},
    {"audio_bitrate", "48k", "encoder bitrate for mp3/opus speech", 0},
    {"player", "auto", "auto | mpg123 | ffplay | mpv | play | aplay | custom command with {file}",
     0},
    {"live_tts", "0", "presenter: speak slides without pre-built audio (1/0)", 0},
    /* ---- display ---- */
    {"image_mode", "blocks", "blocks (half-block colour) | ascii (colour letters) | mono", 0},
    {"theme", "nc", "browser/reader theme: nc (blue panels) | dark | paper", 0},
    {"reader_width", "76", "reader text column width (0 = full width)", 0},
    {"present_split", "50", "default % of width/height given to art in split layouts", 0},
    {"show_hidden", "0", "browser shows dot-files", 0},
    {NULL, NULL, NULL, 0}};

/**
 * Name:        find
 *
 * @brief       Look up a key in the table of known settings.
 *
 * Inputs:
 * @param[in]     key        setting name.
 *
 * Outputs:
 * @return       Pointer to its table entry, or NULL for an unknown key.
 */
static CfgItem *find(const char *key)
{
    for (CfgItem *it = items; it->key; it++)
        if (strcmp(it->key, key) == 0)
            return it;
    return NULL;
}

/* unknown keys (e.g. from a lecture header) are stored here */
static StrList extra_keys, extra_vals;

/**
 * Name:        cfg_set
 *
 * @brief       Set a setting, overriding all earlier layers.
 *
 * Description: Unknown keys are kept in a side list rather than rejected, so lecture headers
 *              can carry keys that a newer or older cursespp understands.
 *
 * Inputs:
 * @param[in]     key        setting name.
 * @param[in]     val        new value (copied).
 *
 * Outputs:
 * @return       Nothing.
 */
void cfg_set(const char *key, const char *val)
{
    CfgItem *it = find(key);
    if (it)
    {
        free(it->val);
        it->val = xstrdup(val);
        return;
    }
    for (int i = 0; i < extra_keys.n; i++)
        if (strcmp(extra_keys.v[i], key) == 0)
        {
            free(extra_vals.v[i]);
            extra_vals.v[i] = xstrdup(val);
            return;
        }
    sl_push(&extra_keys, xstrdup(key));
    sl_push(&extra_vals, xstrdup(val));
}

/**
 * Name:        cfg
 *
 * @brief       Current value of a setting.
 *
 * Inputs:
 * @param[in]     key        setting name.
 *
 * Outputs:
 * @return       The value, the default, or "" for an unknown unset key; never NULL.
 */
const char *cfg(const char *key)
{
    CfgItem *it = find(key);
    if (it)
        return it->val ? it->val : it->def;
    for (int i = 0; i < extra_keys.n; i++)
        if (strcmp(extra_keys.v[i], key) == 0)
            return extra_vals.v[i];
    return "";
}

/**
 * Name:        cfg_int
 *
 * @brief       Current value of a setting as an integer.
 *
 * Inputs:
 * @param[in]     key        setting name.
 *
 * Outputs:
 * @return       atoi() of the value (0 if not numeric).
 */
int cfg_int(const char *key)
{
    return atoi(cfg(key));
}

/**
 * Name:        cfg_double
 *
 * @brief       Current value of a setting as a floating-point number.
 *
 * Inputs:
 * @param[in]     key        setting name.
 *
 * Outputs:
 * @return       atof() of the value.
 */
double cfg_double(const char *key)
{
    return atof(cfg(key));
}

/**
 * Name:        cfg_bool
 *
 * @brief       Current value of a setting as a boolean.
 *
 * Description: Accepts 1, yes, true and on (any case) as true.
 *
 * Inputs:
 * @param[in]     key        setting name.
 *
 * Outputs:
 * @return       1 or 0.
 */
int cfg_bool(const char *key)
{
    const char *v = cfg(key);
    return *v && (*v == '1' || *v == 'y' || *v == 'Y' || *v == 't' || *v == 'T' ||
                  strcasecmp(v, "on") == 0);
}

/**
 * Name:        load_file_cfg
 *
 * @brief       Merge a key = value file into the settings.
 *
 * Description: Blank lines and lines starting with #, ; or [ are ignored, so INI-style section
 *              headers are harmless.  A missing file is silently skipped.
 *
 * Inputs:
 * @param[in]     path       file to read.
 *
 * Outputs:
 * @return       Nothing.
 */
static void load_file_cfg(const char *path)
{
    char *data = read_file(path, NULL);
    if (!data)
        return;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
    {
        char *l = trim(line);
        if (!*l || *l == '#' || *l == ';' || *l == '[')
            continue;
        char *eq = strchr(l, '=');
        if (!eq)
            continue;
        *eq = 0;
        cfg_set(trim(l), trim(eq + 1));
    }
    free(data);
}

/**
 * Name:        cfg_user_path
 *
 * @brief       Path of the per-user config file.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Static string, e.g. ~/.config/cursespp/config.
 */
const char *cfg_user_path(void)
{
    static char *p;
    if (!p)
        p = xasprintf("%s/config", config_dir());
    return p;
}

/**
 * Name:        cfg_load
 *
 * @brief       Load all setting layers (files, then environment).
 *
 * Description: Called once at start-up, before curses is initialised.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Nothing.
 */
void cfg_load(void)
{
    load_file_cfg(cfg_user_path());
    load_file_cfg("cursespp.conf");
    for (CfgItem *it = items; it->key; it++)
    {
        char env[96];
        snprintf(env, sizeof env, "CURSESPP_%s", it->key);
        for (char *c = env; *c; c++)
            *c = (char)toupper((unsigned char)*c);
        const char *v = getenv(env);
        if (v)
            cfg_set(it->key, v);
    }
}

/**
 * Name:        cfg_write_default
 *
 * @brief       Write a complete, commented config file.
 *
 * Description: Every key appears with its help text and current value, so the output is both
 *              documentation and a ready-to-edit configuration.
 *
 * Inputs:
 * @param[in]     fp         stream to write to.
 *
 * Outputs:
 * @return       Nothing.
 */
void cfg_write_default(FILE *fp)
{
    fprintf(fp, "# cursespp configuration  (%s)\n", cfg_user_path());
    fprintf(fp, "# Any key can also be set with an environment variable CURSESPP_<KEY>\n");
    fprintf(fp, "# or inside a lecture file header:  %% set key = value\n\n");
    for (CfgItem *it = items; it->key; it++)
    {
        fprintf(fp, "# %s\n%s = %s\n\n", it->help, it->key, it->val ? it->val : it->def);
    }
}
